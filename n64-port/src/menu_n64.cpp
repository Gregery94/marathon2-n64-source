/*
 * The N64 title screen and main menu (tools/bake_menu.py makes rom:/Menu.n64).
 *
 * They stand in for Marathon 2's 640x480 pictures 1000 (title; with the Bungie
 * splash, that's 1000 and the title is 1001: two intro screens), 1100 and 1101
 * (menu, plain and highlighted) and 1400 (the credits, from
 * src/text/bungiecredits.txt and Aleph One's AUTHORS, scrolling up the screen): draw_full_screen_pict_resource_from_images()
 * asks here first, so the fades, music and menu handling stay as they are.
 * Each screen is composed at 320x240, the size it is shown at, and copied
 * into the menu buffer, which is 320x240 too when this file's screens are in
 * the ROM (screen.cpp); a 640x480 one gets it doubled. The logo is filled from the model's outline with smooth
 * edges; the menu items are text in Bank Gothic Medium.
 */
#include "cseries.h"
#include <SDL.h>
#include <math.h>
#include <string.h>
#include <vector>
#include <string>
#include <stdio.h>
#include <stdarg.h>
#include <malloc.h>	// memalign
#include <rspq.h>
#include <algorithm>
#include "FontHandler.h"
#include "screen_drawing.h"
#include "interface_menus.h"
bool enabled_item(short item);	// Misc/interface.cpp: can this menu item be chosen now
void global_idle_proc(void);	// shell_misc.cpp
void n64_menu_sound(short sound);	// Misc/interface.cpp: a menu sound
#include "SoundManagerEnums.h"

extern "C" {
typedef struct { const uint8_t *mask; int x, y, w, h, stride; uint32_t rgb; int fine, behind; } sdl_n64_text_layer;	// fine: made for 640x480 (x, y too); behind: under spin_present's picture
void sdl_n64_present_layers(const uint16_t *bg, int bg_pitch, const sdl_n64_text_layer *l, int n, int black);	// sdl2-n64
int sdl_n64_spin_kept(void);
void sdl_n64_spin_done(void);	// the finished background it keeps (8 MB) let go
extern int sdl_n64_spin_title_clear;	// sdl_n64_present_spin: how see-through the title is, 0-255
extern int sdl_n64_spin_words;	// sdl_n64_present_spin: the words and the picture are the same as last time while this is (0: they may not be)
void sdl_n64_spin_buffer(uint16_t *px);	// 4 MB: what sdl_n64_present_spin draws in (320x240)
void *sdl_n64_alloc_high(size_t n);
void sdl_n64_present_spin(const uint8_t *pix, const uint16_t *tlut, int w, int h, int art, float angle,
                          const uint8_t *title, float tx, float ty, int tw, int th, float tk, const sdl_n64_text_layer *l, int n,
                          const uint16_t *img, int ix, int iy, int iw, int ih, int istride, float ik, int black);	// sdl2-n64
void sdl_n64_menu_screen_done(void);	// sdl2-n64: back to the 320x240 screen
extern int n64_low_ram;	// sdl2-n64: no Expansion Pak
int sdl_n64_heap_free_kb(void);
int sdl_n64_largest_free_kb(void);
void data_cache_hit_writeback(volatile const void *, unsigned long);	// libdragon
}
static const uint8 k_white[3] = { 236, 236, 236 }, k_gold[3] = { 232, 176, 24 }, k_grey[3] = { 105, 105, 105 };
#ifdef N64_GAME_INF
static const uint8 k_logo[3] = { 168, 168, 168 };	// Infinity's logo is grey metal (its title picture: 140 on average, 200 where it shines)
#elif defined N64_GAME_M1
static const uint8 k_logo[3] = { 0, 107, 231 };	// Marathon 1's is blue (its own credits picture's)
#else
static const uint8 *const k_logo = k_gold;	// the logo on the menu: the highlighted item's gold
#endif
static bool spin_load();	// the main menu's turning background (below)
// (its pictures and where it's got to: see spin_load)
static uint8 *g_spin_pix, *g_spin_title, *g_logo_mask;
static uint16 *g_spin_tlut;
static int g_spin_w, g_spin_h, g_spin_tx, g_spin_ty, g_spin_tw, g_spin_th;
static int g_logo_x, g_logo_y, g_logo_w, g_logo_h;	// (in the art's pixels: g_spin_art to one of 320x240's)
static int g_spin_art = 1;	// 2: the pictures are the 640x480 menu's (SpinL.n64), twice the size; g_spin_tx.. th stay in 320x240 pixels
static bool g_spin_tried;
static float g_spin_angle, g_base_angle;
static uint32 g_spin_last_ms;
static int g_last_kind = -1;	// the screen n64_menu_draw drew last
extern bool n64_menu_still_wanted;
static void spin_present(const std::vector<sdl_n64_text_layer> &l, bool with_title, const uint16 *img, int ix, int iy, int iw, int ih, int istride, int black, float img_k = 1.f);
// The pictures (background, title strip, title, Bungie splash) aren't kept in
// memory: where they are in Menu.n64 is noted, and their rows are read from
// the cartridge when a screen is composed into g_base (~370 KB less while the
// menus are up; without the Expansion Pak the menus didn't fit otherwise).
static size_t g_bg_off, g_title_off, g_strip_off, g_bungie_off;   // RGBA5551 rows, big-endian, in Menu.n64
static int g_strip_h;                   // the main menu's title strip: the background's top rows
static int g_bw, g_bh, g_tx, g_ty, g_tw, g_th;
static uint8 g_logo_rgb[3];
static std::vector<std::vector<float>> g_faces;   // x, y pairs, in pixels
static SDL_Surface *g_comp;             // 320x240 in the menu buffer's format
static SDL_Surface *g_base;             // the screen's unchanging parts (n64_menu_draw)
static int g_base_kind = -1;            // which screen g_base holds
static bool g_loaded, g_missing;
// text, drawn at build time as coverage masks (tools/bake_menu.py): the credits'
// lines and the menu's labels. Blending a mask is a quick loop; Aleph One's
// text drawing (a temporary 32-bit image per string, blended per pixel)
// made each credits frame take about a quarter of a second
struct text_mask { int id, x, y, w, h; const uint8 *m; };   // id: heading flag, or menu item
static std::vector<text_mask> g_credits, g_labels, g_labels_fine;	// (fine: the labels for 640x480, from SpinL.n64)
static inline int stride_of(const text_mask &t) { return (t.w + 7) & ~7; }
struct versus_map { int level, flags, pw, ph; size_t preview_off = 0; std::string name; };	// (the preview: RGBA5551, big-endian, at preview_off in Menu.n64; read when shown)
// Survival's maps: the four the Xbox Live Arcade port made for it, in their own
// map file (Survival.sceA), by level number there
enum { SURVIVAL_MAPS = 0x8000 };
// (a ROM built without XBLA Survival's maps, which the public source doesn't come with: the menu greys SURVIVAL out)
bool n64_survival_there()
{
	static int there = -1;
	if (there < 0) { SDL_RWops *f = SDL_RWFromFile("rom:/Survival.sceA", "rb"); there = f != nullptr; if (f) SDL_RWclose(f); }
	return there != 0;
}
static const struct { int level; const char *name; } k_survival_maps[] = {
	{ 3, "Calm Like Your Mom" }, { 1, "Full Roaming Vapor" }, { 2, "Road Warrior" }, { 0, "Sonic Electronic Ball Breakers" },
};
static std::vector<uint8> g_preview;	// a map's preview, as read (map_screen)
// room in it for one of these; false: there's none (the picture's left out: the game stopped there once, on 4 MB)
static bool preview_room(size_t n)
{
	if (g_preview.capacity() < n) {
		std::vector<uint8>().swap(g_preview);
		void *p = memalign(16, n + 64);	// (this way sounds are unloaded to make room, and it can fail)
		if (!p) return false;
		free(p);
		g_preview.reserve(n);
	}
	g_preview.resize(n);
	return true;
}
static std::vector<versus_map> g_maps;  // the versus lobby's maps (preview: RGBA5551, big-endian)
static int g_bungie_w, g_bungie_h;
static int g_credits_h;                 // the credits' height: they scroll up the screen
static float g_scroll;                  // how far they've scrolled
enum { CREDITS_BASE = 1400 };

// MenuL.n64 (8 MB, tools/bake_menu.py): the credits' lines at 640x480. Too
// much to keep: only where they are is, a line's mask read as it scrolls in
// (and freed once it's gone)
struct fine_line { int id, x, y, w, h; uint32 off; uint8 *m; };
static std::vector<fine_line> g_credits_fine;
struct fine_picture { int w, h, x, y; uint32 off; uint16 *px; };
static fine_picture g_splash, g_title_fine;	// the Bungie splash's logo and the title screen's title, on black (px: read while it's up)
static void drop_fine_picture(fine_picture &p) { free(p.px); p.px = nullptr; }
static void drop_fine_lines() { for (auto &t : g_credits_fine) { free(t.m); t.m = nullptr; } }

static uint16 be16(const uint8 *p) { return (uint16) ((p[0] << 8) | p[1]); }
// the loading screen's logo (make_loading_logo, below)
static std::vector<uint8> g_load_logo;
static int g_load_logo_w, g_load_logo_h;
enum { LOAD_LOGO_H = 72 };	// pixels tall on the 320x240 loading screen
static void make_loading_logo();

// Menu.n64 is read a piece at a time, each part into its own block: after a
// game the heap is in pieces, and one block for the whole file (851 KB) may
// not fit even with plenty free in all.
struct menu_reader {
	SDL_RWops *f; size_t at = 0, len = 0; bool ok = true;
	bool get(void *p, size_t n) {
		if (!ok || at + n > len || (n && SDL_RWread(f, p, 1, n) != n)) { ok = false; return false; }
		at += n; return true;
	}
	uint16 u16() { uint8 b[2] = { 0, 0 }; get(b, 2); return be16(b); }
	// n RGBA5551 pixels: skipped, and where they are returned (0: not there)
	size_t skip_pixels(size_t n) {
		const size_t where = at;
		if (!ok || at + n * 2 > len || SDL_RWseek(f, (Sint64) (n * 2), RW_SEEK_CUR) < 0) { ok = false; return 0; }
		at += n * 2;
		return where;
	}
	uint8 u8() { uint8 b = 0; get(&b, 1); return b; }
	bool has(size_t n) const { return ok && at + n <= len; }
	void align8() { uint8 pad[8]; get(pad, ((at + 7) & ~(size_t) 7) - at); }
	// n RGBA5551 pixels, big-endian in the file, into a new block (native order)
	uint16 *pixels(size_t n) {
		uint16 *p = (uint16 *) malloc(n * 2 + 2);
		if (!p) { ok = false; return NULL; }
		if (!get(p, n * 2)) { free(p); return NULL; }
		for (size_t i = 0; i < n; i++) p[i] = be16((const uint8 *) &p[i]);
		return p;
	}
};
// 8 MB: the map screen's pictures, read ahead while the main menu (versus_preload) or the lobby's
// up (map_cache_tick: one a frame at most), so the map screen copies from memory. All
// freed before a game loads or the credits: levels and terminals have the memory as before
struct map_cache {
	bool on, full;	// (full: no more read ahead)
	int k;	// the map screen's scale (0: it can't be opened, no small ones)
	std::vector<uint16 *> small;	// by g_maps' index (averaged)
	std::vector<uint8> src;	// a 160x92 picture being scaled
	uint16 *part; int part_of, part_rows;	// ...into this, g_maps' index, rows done: a few a frame (all at once took 45 ms, the menu's background jerked)
	uint16 *sheet; bool sheet_tried;	// map_screen's, got before the pictures (4 MB: when the lobby opens)
};
static map_cache g_mc;
static void map_cache_free()
{
	if (g_mc.on) rspq_wait();	// (the last frame may still be drawing from them)
	for (auto *p : g_mc.small) free(p);
	free(g_mc.sheet); free(g_mc.part);
	g_mc = map_cache();
}
static void lobby_logo_free();
static void free_menu_parts()
{
	map_cache_free(); lobby_logo_free();
	drop_fine_lines(); g_credits_fine.clear();
	for (auto *p : { &g_splash, &g_title_fine }) { drop_fine_picture(*p); *p = {}; }
	g_bg_off = g_title_off = g_strip_off = g_bungie_off = 0;
	for (auto *v : { &g_credits, &g_labels }) { for (auto &t : *v) free((void *) t.m); v->clear(); }
	g_bungie_w = g_bungie_h = 0;
	g_maps.clear();
	g_faces.clear();
	std::vector<uint8>().swap(g_preview);
}

static void load_fine()
{
	drop_fine_lines(); g_credits_fine.clear();
	for (auto *p : { &g_splash, &g_title_fine }) { drop_fine_picture(*p); *p = {}; }
	if (n64_low_ram) return;
	SDL_RWops *f = SDL_RWFromFile("rom:/MenuL.n64", "rb");
	if (!f) return;
	uint8 b[16];
	auto be32 = [](const uint8 *p) { return ((uint32) be16(p) << 16) | be16(p + 2); };
	if (SDL_RWread(f, b, 1, 8) == 8 && !memcmp(b, "N6ML", 4)) {
		const int nl = be16(b + 4);
		for (int i = 0; i < nl && SDL_RWread(f, b, 1, 16) == 16; i++)
			g_credits_fine.push_back({ b[0], (int16) be16(b + 2), (int16) be16(b + 4), be16(b + 6), be16(b + 8), be32(b + 12), nullptr });
		for (auto *p : { &g_splash, &g_title_fine }) if (SDL_RWread(f, b, 1, 16) == 16) *p = { be16(b), be16(b + 2), be16(b + 4), be16(b + 6), be32(b + 8), nullptr };
	}
	SDL_RWclose(f);
}
static bool load()
{
	if (g_loaded) return true;
	if (g_missing) return false;
	menu_reader r;
	r.f = SDL_RWFromFile("rom:/Menu.n64", "rb");
	if (!r.f) { g_missing = true; return false; }
	{ Sint64 len = SDL_RWsize(r.f); r.len = len > 0 ? (size_t) len : 0; }
	char magic[4] = { 0 };
	if (r.len <= 12 || !r.get(magic, 4) || memcmp(magic, "N6MU", 4)) { SDL_RWclose(r.f); g_missing = true; return false; }
	g_bw = r.u16(); g_bh = r.u16();
	g_bg_off = r.skip_pixels((size_t) g_bw * g_bh);
	g_strip_h = r.u16();
	g_strip_off = r.skip_pixels((size_t) g_bw * g_strip_h);
	g_tx = r.u16(); g_ty = r.u16(); g_tw = r.u16(); g_th = r.u16();
	g_title_off = r.skip_pixels((size_t) g_tw * g_th);
	{ uint8 rgb[4]; r.get(rgb, 4); memcpy(g_logo_rgb, rgb, 3); }
	if (!r.ok || !g_bg_off || !g_strip_off || !g_title_off) { SDL_RWclose(r.f); free_menu_parts(); g_missing = true; return false; }
	int nf = r.u16();
	g_faces.assign(nf, {});
	for (int k = 0; k < nf && r.ok; k++) {
		int n = r.u16();
		for (int i = 0; i < n && r.ok; i++) {
			const int16 fx = (int16) r.u16(), fy = (int16) r.u16();
			g_faces[k].push_back(fx / 16.0f);
			g_faces[k].push_back(fy / 16.0f);
		}
	}
	g_credits.clear(); g_labels.clear(); g_credits_h = 0;
	auto masks = [&](std::vector<text_mask> &out, int n) {
		for (int i = 0; i < n && r.has(10); i++) {
			text_mask t;
			t.id = r.u8(); r.u8(); t.x = (int16) r.u16(); t.y = (int16) r.u16();
			t.w = r.u16(); t.h = r.u16();
			r.align8();	// 8-byte aligned, rows padded to 8 (the RDP draws them)
			const size_t bytes = (size_t) stride_of(t) * t.h;
			if (!r.has(bytes)) break;
			uint8 *m = (uint8 *) memalign(8, bytes ? bytes : 8);
			if (!m) { r.ok = false; break; }
			if (!r.get(m, bytes)) { free(m); break; }
			data_cache_hit_writeback(m, bytes);	// the RDP reads them
			t.m = m;
			out.push_back(t);
		}
	};
	if (r.has(4)) {
		g_credits_h = r.u16();
		masks(g_credits, r.u16());
	}
	if (r.has(2)) masks(g_labels, r.u16());
	g_bungie_w = g_bungie_h = 0;
	if (r.has(4)) {
		const int w = r.u16(), h = r.u16();
		if (w && h && r.has((size_t) w * h * 2)) {
			g_bungie_off = r.skip_pixels((size_t) w * h);
			if (g_bungie_off) { g_bungie_w = w; g_bungie_h = h; }
		}
	}
	// the versus lobby's maps
	g_maps.clear();
	if (r.has(2)) {
		const int n = r.u16();
		for (int i = 0; i < n && r.has(5); i++) {
			versus_map m;
			m.level = r.u16(); m.flags = r.u16();
			const int len = r.u8();
			if (!r.has(len + 4)) break;
			m.name.resize(len); r.get(&m.name[0], len);
			m.pw = r.u16(); m.ph = r.u16();
			const size_t bytes = (size_t) m.pw * m.ph * 2;
			if (!r.has(bytes)) break;
			m.preview_off = r.skip_pixels((size_t) m.pw * m.ph);
			if (!m.preview_off && bytes) break;
			g_maps.push_back(m);
		}
	}
	if (n64_survival_there()) for (auto &s : k_survival_maps) {	// (no pictures yet)
		versus_map m;
		m.level = s.level; m.flags = SURVIVAL_MAPS; m.pw = m.ph = 0; m.name = s.name;
		g_maps.push_back(m);
	}
	SDL_RWclose(r.f);
	g_loaded = true;
	if (g_load_logo.empty()) make_loading_logo();
	load_fine();
	return true;
}

// The logo `tall` pixels high (and one of margin all round) as a coverage mask, w x h, row by row
struct logo_drawing {
	std::vector<std::vector<float>> faces;	// (moved and scaled into the mask)
	std::vector<float> cov, xs;
	int w = 0, h = 0;
	bool start(int tall)
	{
		float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
		for (auto &f : g_faces)
			for (size_t i = 0; i + 1 < f.size(); i += 2) {
				x0 = fminf(x0, f[i]); x1 = fmaxf(x1, f[i]); y0 = fminf(y0, f[i + 1]); y1 = fmaxf(y1, f[i + 1]);
			}
		if (x0 > x1 || y1 - y0 < 1) return false;
		const float s = tall / (y1 - y0);
		w = (int) ceilf((x1 - x0) * s) + 2; h = tall + 2;
		faces = g_faces;
		for (auto &f : faces)
			for (size_t i = 0; i + 1 < f.size(); i += 2) { f[i] = (f[i] - x0) * s + 1; f[i + 1] = (f[i + 1] - y0) * s + 1; }
		return true;
	}
	// row y, as draw_logo does it (even-odd, 4 sub-rows a row, exact coverage across)
	void row(int y, uint8 *out)
	{
		cov.assign(w, 0.0f);
		for (int sub = 0; sub < 4; sub++) {
			const float sy = y + (sub + 0.5f) / 4;
			for (auto &f : faces) {
				xs.clear();
				const int n = (int) f.size() / 2;
				for (int i = 0; i < n; i++) {
					const float ax = f[2 * i], ay = f[2 * i + 1], bx = f[2 * ((i + 1) % n)], by = f[2 * ((i + 1) % n) + 1];
					if ((ay <= sy) != (by <= sy)) xs.push_back(ax + (sy - ay) / (by - ay) * (bx - ax));
				}
				std::sort(xs.begin(), xs.end());
				for (size_t i = 0; i + 1 < xs.size(); i += 2) {
					const float a = fmaxf(xs[i], 0), b = fminf(xs[i + 1], (float) w);
					if (b <= a) continue;
					const int ia = (int) a, ib = (int) b;
					if (ia == ib) cov[ia] += (b - a) / 4;
					else {
						cov[ia] += (ia + 1 - a) / 4;
						for (int x = ia + 1; x < ib; x++) cov[x] += 0.25f;
						if (ib < w) cov[ib] += (b - ib) / 4;
					}
				}
			}
		}
		for (int x = 0; x < w; x++) out[x] = (uint8) lroundf(fminf(cov[x], 1.0f) * 255);
	}
};
// The huge, faint logo behind Versus' and Options' words (the user's idea): LOBBY_LOGO percent solid, 0 none
// It's in the cartridge, drawn at build time (tools/bake_menu.py, write_faint_logo): drawing it here held the
// screen up for 0.3 s when Options, Cheats, Versus or NEW GAME was opened soon after the menu came up
enum { LOBBY_LOGO = 22 };	// (12 till 2026-12-26: the user's wish)
static struct { uint8 *px; int w, h, stride, rows; SDL_RWops *file; bool none; } g_lobby_logo;	// (rows: read so far; file: null when it's all there; none: no room for it, not tried again till the screen's left)
static void lobby_logo_free()
{
	if (g_lobby_logo.px) rspq_wait();	// (the last frame may still be drawing it)
	free(g_lobby_logo.px);
	if (g_lobby_logo.file) SDL_RWclose(g_lobby_logo.file);
	g_lobby_logo = {};
}
// `rows` more rows of it, k: 2 for 640x480. True when it's all there, or can't be had
static bool lobby_logo_draw(int k, int rows)
{
	auto &l = g_lobby_logo;
	if (LOBBY_LOGO == 0 || l.none || (l.px && !l.file)) return true;
	if (!l.px) {
		uint8 b[16];
		SDL_RWops *f = SDL_RWFromFile("rom:/FaintLogo.n64", "rb");
		if (!f || SDL_RWread(f, b, 1, 16) != 16 || memcmp(b, "N6FL", 4)) { if (f) SDL_RWclose(f); l.none = true; return true; }
		const int at = k == 2 ? 4 : 8;
		l.w = be16(b + at); l.h = be16(b + at + 2); l.stride = (l.w + 7) & ~7; l.rows = 0;
		if (k != 2) SDL_RWseek(f, ((be16(b + 4) + 7) & ~7) * be16(b + 6), RW_SEEK_CUR);
		// (asked first: a failing memalign unloads sounds to make room)
		if (sdl_n64_largest_free_kb() >= l.stride * l.h / 1024 + 5) l.px = (uint8 *) memalign(16, (size_t) l.stride * l.h);	// (180 KB or so at 640x480, a quarter of that on 4 MB; no room: no logo)
		if (!l.px) { SDL_RWclose(f); l.none = true; return true; }
		l.file = f;
	}
	if (rows > l.h - l.rows) rows = l.h - l.rows;
	uint8 *to = l.px + (size_t) l.rows * l.stride;
	const size_t bytes = (size_t) rows * l.stride, got = SDL_RWread(l.file, to, 1, bytes);
	if (got < bytes) memset(to + got, 0, bytes - got);
	l.rows += rows;
	if (l.rows < l.h) return false;
	data_cache_hit_writeback(l.px, (unsigned long) l.stride * l.h);
	SDL_RWclose(l.file); l.file = nullptr;
	return true;
}
// The logo for the loading screen (sdl2-n64's sdl_n64_loading): drawn once,
// small, when the menu data is loaded, and kept, since the menu's own data is
// freed while levels load
static void make_loading_logo()
{
	logo_drawing d;
	if (!d.start(LOAD_LOGO_H)) return;
	g_load_logo.assign((size_t) d.w * d.h, 0);
	for (int y = 0; y < d.h; y++) d.row(y, &g_load_logo[(size_t) y * d.w]);
	g_load_logo_w = d.w; g_load_logo_h = d.h;
}
extern "C" const uint8_t *n64_loading_logo(int *w, int *h)
{
	// (made when the title screen loads the menu data; never loaded here: it's large)
	*w = g_load_logo_w; *h = g_load_logo_h;
	return g_load_logo.empty() ? NULL : g_load_logo.data();
}

static void spin_free();
void n64_menu_fonts_forget();
void n64_menu_free()	// a level is starting (n64_release_menu_buffers)
{
	n64_menu_fonts_forget();
	spin_free();
	free_menu_parts();
	if (g_comp) { SDL_FreeSurface(g_comp); g_comp = NULL; }
	if (g_base) { SDL_FreeSurface(g_base); g_base = NULL; }
	g_base_kind = -1;
	g_loaded = false;
	sdl_n64_menu_screen_done();	// (640x480's buffers given back before the level loads)
}

bool n64_menu_handles(int pict)
{
	if (pict >= CREDITS_BASE && pict < CREDITS_BASE + 7)	// the credits (NUMBER_OF_CREDIT_SCREENS): one scrolling screen
		return pict == CREDITS_BASE && load() && !g_credits.empty();
	if (pict == 1001) return load() && g_bungie_off;	// the title, after the splash
	return (pict == 1000 || pict == 1100 || pict == 1101) && load();
}
// images_picture_exists(): the credits are one screen, so the others are skipped
bool n64_menu_credits_page_missing(int pict)
{
	return pict > CREDITS_BASE && pict < CREDITS_BASE + 7 && load() && !g_credits.empty();
}

// the credits start a little way up from the bottom of the screen
#define SCROLL_START 24.0f
#define CREDITS_FADE_MS 800	// their fade-in, drawn over them by the RDP
static int g_fade_ms;
static bool g_first_frame;
static bool g_at_end;	// the title and logo have got to the menu's places
#define ITEMS_FADE_MS 600	// the menu's items fading in
#define CREDITS_END_GAP 60	// (between the last line and the title)
// which item a label is of, 0 if it's not the one to show: NEW GAME has two (tools/bake_menu.py), the second (64 more) once New Game + is there
extern "C" int n64_new_game_plus_open(void);	// sdl2-n64
static int label_item(int id)
{
	const int item = id & 63;
	return item == iNewGame && (id > 63) != (n64_new_game_plus_open() != 0) ? 0 : item;
}
// the main menu's items as text layers, each with its shadow; clear: how see-through, in the top byte
static void push_labels(std::vector<sdl_n64_text_layer> &layers, int highlight, uint32_t clear)
{
	const int fine = g_spin_art == 2 && !g_labels_fine.empty(), sh = fine ? 2 : 1;
	for (auto &t : fine ? g_labels_fine : g_labels) {
		const int item = label_item(t.id);
		if (!item) continue;
		const uint8 *c = !enabled_item((short) item) ? k_grey : item == highlight ? k_gold : k_white;
		layers.push_back({ t.m, t.x + sh, t.y + sh, t.w, t.h, stride_of(t), clear, fine });
		layers.push_back({ t.m, t.x, t.y, t.w, t.h, stride_of(t), clear | (uint32_t) ((c[0] << 16) | (c[1] << 8) | c[2]), fine });
	}
}
static float g_spin_title_y = -10000;	// spin_present: the title's top (-10000: the menu's)
void n64_menu_credits_reset() { drop_fine_lines(); g_scroll = SCROLL_START; g_fade_ms = CREDITS_FADE_MS; g_first_frame = true; g_at_end = false; }	// (no fade-in: a cut from the menu)

// Moves the credits on by dt_ms (24 pixels a second; stick down: up to 8x
// faster, stick up: back) and draws them into dst. False once they've all
// gone off the top.
bool n64_menu_credits_tick(SDL_Surface *dst, int dt_ms, int stick_y, bool fading)
{
	if (g_first_frame) { dt_ms = 0; g_first_frame = false; }	// (the time since the last credits isn't theirs)
	extern bool n64_menu_draw(int pict, SDL_Surface *dst, int highlight);
	float t = stick_y / 70.0f;
	if (t > 1) t = 1;
	if (t < -1) t = -1;
	if (t > -0.12f && t < 0.12f) t = 0;           // dead zone
	const float speed = t < 0 ? 24.0f * (1 - 7 * t) : 24.0f * (1 - 4 * t);   // pixels a second
	g_scroll += speed * dt_ms / 1000.0f;
	if (g_scroll < SCROLL_START) g_scroll = SCROLL_START;
	// the end (the menu's background turning): after the last line, the title
	// and the logo scroll up to where the main menu has them and stop there;
	// the main menu takes over at once (a cut: the rest's the same) and fades its items in
	// round them, taking presses already. (Held here 2 s, it looked like the menu but took none)
	const bool ending = spin_load() && g_spin_title && g_logo_mask && !fading;
	const int title_c = g_credits_h + CREDITS_END_GAP;	// the title's top, in the credits' own space
	const float stop = (float) (240 - g_spin_ty + title_c);	// the scroll that puts it at the menu's place
	if (ending && (g_scroll >= stop || g_at_end)) { g_scroll = stop; g_at_end = true; }	// (once there it stays: the stick no longer moves it)
	if (fading) {	// fading in: into the menu buffer, which the fade shows (scrolling already)
		n64_menu_draw(CREDITS_BASE, dst, -1);
		return true;
	}
	if (g_base_kind != CREDITS_BASE) n64_menu_draw(CREDITS_BASE, dst, -1);	// composes the background
	if ((!g_base && !g_spin_pix) || g_base_kind != CREDITS_BASE) return false;
	// the RDP draws the frame: the background, then each visible line's shadow and text
	static std::vector<sdl_n64_text_layer> layers;
	layers.clear();
	const int art = ending || (spin_load() && !fading) ? g_spin_art : 1;
	if (art == 2 && !g_credits_fine.empty()) {	// at 640x480: the lines made for it, read as they come in
		const int fdy = 480 - (int) (g_scroll * 2);
		SDL_RWops *f = nullptr;
		for (auto &t : g_credits_fine) {
			int top = t.y + fdy, h = t.h, skip = 0;
			if (top + h < -80 || top > 560) { free(t.m); t.m = nullptr; continue; }	// (well off the screen: no frame still being drawn uses it)
			if (top + h + 2 <= 0 || top >= 480) continue;
			const int stride = (t.w + 7) & ~7;
			if (!t.m) {
				const size_t bytes = (size_t) stride * t.h;
				if (!f && !(f = SDL_RWFromFile("rom:/MenuL.n64", "rb"))) break;
				uint8 *m = (uint8 *) memalign(16, bytes);
				if (!m) continue;
				if (SDL_RWseek(f, (Sint64) t.off, RW_SEEK_SET) < 0 || SDL_RWread(f, m, 1, bytes) != bytes) { free(m); continue; }
				data_cache_hit_writeback(m, (unsigned long) bytes);
				t.m = m;
			}
			if (top < 0) { skip = -top; h -= skip; top = 0; }
			if (top + h > 478) h = 478 - top;	// (room for the shadow's extra rows)
			if (h <= 0) continue;
			const uint8 *m = t.m + (size_t) skip * stride, *c = t.id ? k_gold : k_white;
			layers.push_back({ m, t.x + 2, top + 2, t.w, h, stride, 0, 1 });
			layers.push_back({ m, t.x, top, t.w, h, stride, (uint32_t) ((c[0] << 16) | (c[1] << 8) | c[2]), 1 });
		}
		if (f) SDL_RWclose(f);
	}
	else {
	const int dy = 240 - (int) g_scroll;
	for (auto &t : g_credits) {
		int top = t.y + dy, h = t.h, skip = 0;
		if (top + h + 1 <= 0 || top >= 240) continue;
		if (top < 0) { skip = -top; h -= skip; top = 0; }
		if (top + h > 239) h = 239 - top;	// (room for the shadow's extra row)
		if (h <= 0) continue;
		const uint8 *m = t.m + (size_t) skip * stride_of(t);
		const uint8 *c = t.id ? k_gold : k_white;
		layers.push_back({ m, t.x + 1, top + 1, t.w, h, stride_of(t), 0 });
		layers.push_back({ m, t.x, top, t.w, h, stride_of(t), (uint32_t) ((c[0] << 16) | (c[1] << 8) | c[2]) });
	}
	}
	g_fade_ms += dt_ms;
	int black = 0;
	if (g_fade_ms < CREDITS_FADE_MS) {	// eased: starts and ends gently
		const float t = (float) g_fade_ms / CREDITS_FADE_MS, e = t * t * (3 - 2 * t);
		black = (int) lroundf(255 * (1 - e));
	}
	if (ending) {
		const float ty = title_c + 240 - (float) (int) (g_scroll * art) / art;	// the title (its top), then the logo, as on the menu below it
		if (ty < 240) {
			const int ly = g_logo_y + (int) lroundf((ty - g_spin_ty) * g_spin_art), bottom = 240 * g_spin_art - 1;
			int h = g_logo_h;
			if (ly < bottom) {
				if (ly + h > bottom) h = bottom - ly;
				if (h > 0) layers.insert(layers.begin(), { g_logo_mask, g_logo_x, ly, g_logo_w, h, (g_logo_w + 7) & ~7, (uint32_t) ((k_logo[0] << 16) | (k_logo[1] << 8) | k_logo[2]), g_spin_art == 2 });
			}
			g_spin_title_y = ty;
			spin_present(layers, true, nullptr, 0, 0, 0, 0, 0, black);
			g_spin_title_y = -10000;
		} else spin_present(layers, false, nullptr, 0, 0, 0, 0, 0, black);
		return !g_at_end;
	}
	if (spin_load()) spin_present(layers, false, nullptr, 0, 0, 0, 0, 0, black);	// (the background turning on)
	else sdl_n64_present_layers((const uint16_t *) g_base->pixels, g_base->pitch, layers.data(), (int) layers.size(), black);
	return g_scroll < g_credits_h + 240;
}

static inline uint16 mix5551(uint16 p, const uint8 *rgb, float a)
{
	int r = (p >> 11) & 31, g = (p >> 6) & 31, b = (p >> 1) & 31;
	r += (int) lroundf(((rgb[0] >> 3) - r) * a);
	g += (int) lroundf(((rgb[1] >> 3) - g) * a);
	b += (int) lroundf(((rgb[2] >> 3) - b) * a);
	return (uint16) ((r << 11) | (g << 6) | (b << 1) | 1);
}

// fills the logo's faces (even-odd, so the outline's hole stays open) with
// smooth edges: 4 sub-rows per pixel row, exact coverage across each row
static void draw_logo(uint16 *px, int pitch, int w, int h, float opacity = 1.0f, const uint8 *rgb = nullptr)
{
	if (!rgb) rgb = g_logo_rgb;	// (the model's colour, as on the title screen)
	float ymin = 1e9f, ymax = -1e9f;
	for (auto &f : g_faces)
		for (size_t i = 1; i < f.size(); i += 2) { ymin = fminf(ymin, f[i]); ymax = fmaxf(ymax, f[i]); }
	if (ymin > ymax) return;
	std::vector<float> cov(w), xs;
	for (int y = (int) floorf(ymin) < 0 ? 0 : (int) floorf(ymin); y < h && y <= (int) ceilf(ymax); y++) {
		std::fill(cov.begin(), cov.end(), 0.0f);
		int cx0 = w, cx1 = -1;
		for (int sub = 0; sub < 4; sub++) {
			const float sy = y + (sub + 0.5f) / 4;
			for (auto &f : g_faces) {
				xs.clear();
				const int n = (int) f.size() / 2;
				for (int i = 0; i < n; i++) {
					const float x0 = f[2 * i], y0 = f[2 * i + 1], x1 = f[2 * ((i + 1) % n)], y1 = f[2 * ((i + 1) % n) + 1];
					if ((y0 <= sy) != (y1 <= sy)) xs.push_back(x0 + (sy - y0) / (y1 - y0) * (x1 - x0));
				}
				std::sort(xs.begin(), xs.end());
				for (size_t i = 0; i + 1 < xs.size(); i += 2) {
					const float a = fmaxf(xs[i], 0), b = fminf(xs[i + 1], (float) w);
					if (b <= a) continue;
					const int ia = (int) a, ib = (int) b;
					if (ia == ib) cov[ia] += (b - a) / 4;
					else {
						cov[ia] += (ia + 1 - a) / 4;
						for (int x = ia + 1; x < ib; x++) cov[x] += 0.25f;
						if (ib < w) cov[ib] += (b - ib) / 4;
					}
					cx0 = std::min(cx0, ia); cx1 = std::max(cx1, std::min(ib, w - 1));
				}
			}
		}
		uint16 *row = (uint16 *) ((uint8 *) px + y * pitch);
		for (int x = cx0; x <= cx1; x++)
			if (cov[x] > 0.002f) row[x] = mix5551(row[x], rgb, fminf(cov[x], 1.0f) * opacity);
	}
}

// Bank Gothic Medium (baked in sizes 8-16 by tools/bake_fonts.py)
static FontSpecifier g_fonts[17];
static bool g_fonts_ready[17];
void n64_menu_fonts_forget()	// (made when first used, in the middle of whatever's in memory then: given back with it)
{
	for (int i = 0; i < 17; i++) if (g_fonts_ready[i]) { unload_font(g_fonts[i].Info); g_fonts[i].Info = nullptr; g_fonts_ready[i] = false; }
}
static font_info *font(int size)
{
	FontSpecifier *fonts = g_fonts;
	bool *ready = g_fonts_ready;
	if (size < 8) size = 8;
	if (size > 16) size = 16;
	if (!ready[size]) {
		FontSpecifier &f = fonts[size];
		f.NameSet = ""; f.File = "BankGothic"; f.Size = size; f.Style = 0; f.AdjustLineHeight = 0;
		f.Init();
		ready[size] = true;
	}
	return fonts[size].Info;
}

// align: -1 right edge at x, 0 centred on x, 1 left edge at x; gold or white, with a shadow
// While g_rec is set, text() doesn't draw: each piece becomes a coverage mask
// and two text layers (its shadow, then it) in *g_rec, for the RDP to draw
// over the turning background (the screens over it: Options, the lobby)
static std::vector<sdl_n64_text_layer> *g_rec;
// (font and s: what it's of, so a screen written again takes over the words it still has. Moving through
// the lobby, with every word made again each step, stuttered: only their colours change. Null: never taken over)
struct rec_mask { uint8 *p; const void *font; std::string s; };
static std::vector<rec_mask> *g_rec_masks, g_rec_old;	// (old: the screen's from last time, not taken over yet)
static const uint8 *g_text_rgb;	// text() in this colour instead of its gold or white (a player's own, in the lobby)
// The last frame may still be being drawn (8 MB: spin_present doesn't wait), and it reads the masks:
// freed under it, a new line's mask landed where an old one was (moving through the lobby with four
// players, PLAYER 4 came out as pieces of VERSUS, on the console). So wait for the RDP first
static void free_masks(std::vector<rec_mask> &m)
{
	if (m.empty()) return;
	rspq_wait();
	for (auto &t : m) free(t.p);
	m.clear();
}
static int g_rec_times;	// how many times a screen's words have been made (never 0 once one has)
static void rec_begin(std::vector<sdl_n64_text_layer> *l, std::vector<rec_mask> *m)
{
	if (++g_rec_times <= 0) g_rec_times = 1;
	free_masks(g_rec_old); g_rec_old.swap(*m); l->clear();
	g_rec = l; g_rec_masks = m;
}
static void rec_end() { g_rec = nullptr; g_rec_masks = nullptr; free_masks(g_rec_old); }	// (waits for the RDP only if a word's gone)
// the mask of s in this font, if the screen has it already (null: to be made)
static uint8 *rec_have(const void *font, const char *s)
{
	for (auto &t : *g_rec_masks) if (t.font == font && t.s == s) return t.p;	// (the same word twice: one mask)
	for (size_t i = 0; i < g_rec_old.size(); i++) if (g_rec_old[i].font == font && g_rec_old[i].s == s) {
		g_rec_masks->push_back(g_rec_old[i]);
		g_rec_old.erase(g_rec_old.begin() + i);
		return g_rec_masks->back().p;
	}
	return nullptr;
}
static uint8 *rec_alloc(size_t bytes)
{
	uint8 *m = (uint8 *) memalign(16, bytes);
	if (!m && !g_rec_old.empty()) { free_masks(g_rec_old); m = (uint8 *) memalign(16, bytes); }	// (4 MB: the old words' room)
	return m;
}
static void rec_text(const char *s, int x, int baseline, bool gold, font_info *f)
{
	const int w = text_width(s, f, 0) + 2, asc = f->get_ascent(), h = f->get_height() + 2;
	if (w <= 2) return;
	const int stride = (w + 7) & ~7;
	uint8 *m = rec_have(f, s);
	if (!m) {
		SDL_Surface *t = SDL_CreateRGBSurface(SDL_SWSURFACE, w, h, 16, 0xF800, 0x07C0, 0x003E, 0);
		if (!t) return;
		SDL_FillRect(t, NULL, 0);
		draw_text(t, s, 0, asc, SDL_MapRGB(t->format, 255, 255, 255), f, 0);
		if (!(m = rec_alloc((size_t) stride * h))) { SDL_FreeSurface(t); return; }
		memset(m, 0, (size_t) stride * h);
		for (int y = 0; y < h; y++) {
			const uint16 *r = (const uint16 *) ((const uint8 *) t->pixels + y * t->pitch);
			for (int i = 0; i < w; i++) m[(size_t) y * stride + i] = (uint8) (((r[i] >> 6) & 31) * 255 / 31);	// (white on black: the green's the coverage)
		}
		data_cache_hit_writeback(m, (unsigned long) stride * h);
		SDL_FreeSurface(t);
		g_rec_masks->push_back({ m, f, s });
	}
	const uint8 *c = g_text_rgb ? g_text_rgb : gold ? k_gold : k_white;
	g_rec->push_back({ m, x + 1, baseline - asc + 1, w, h, stride, 0 });
	g_rec->push_back({ m, x, baseline - asc, w, h, stride, (uint32_t) ((c[0] << 16) | (c[1] << 8) | c[2]) });
}
// The same words for the 640x480 screen: Bank Gothic at twice the size
// (rom:/fonts/f6_<size>.fnt, tools/bake_fonts.py: 4-bit coverage), read here
// rather than by Aleph One's fonts, so they go with the menu (spin_free)
static std::vector<uint8> g_fine_font[29];
static bool read_font(std::vector<uint8> &d, int size)
{
	char path[32]; snprintf(path, sizeof path, "rom:/fonts/f6_%d.fnt", size);
	SDL_RWops *f = SDL_RWFromFile(path, "rb");
	if (!f) return false;
	const Sint64 len = SDL_RWsize(f);
	if (len > 10) { d.resize((size_t) len); if (SDL_RWread(f, d.data(), 1, d.size()) != d.size() || memcmp(d.data(), "A1F4", 4)) d.clear(); }
	SDL_RWclose(f);
	return !d.empty();
}
static const std::vector<uint8> *fine_font(int size)
{
	if (size < 16 || size > 28) return nullptr;
	std::vector<uint8> &d = g_fine_font[size];
	return !d.empty() || read_font(d, size) ? &d : nullptr;
}
static const uint8 *fine_glyph(const std::vector<uint8> &d, int code)
{
	const int n = be16(&d[8]);
	for (int i = 0; i < n; i++) if (be16(&d[10 + 12 * i]) == code) return &d[10 + 12 * i];
	return nullptr;
}
// s in font d, in *g_rec's layers; x and baseline in 320x240 pixels, the font for a screen k times that (1 or 2)
static bool rec_text_font(const std::vector<uint8> &d, int k, const char *s, int x, int baseline, int align, bool gold)
{
	enum { PAD = 3 };	// (a glyph reaching out past its place)
	int adv = 0;
	for (const char *p = s; *p; p++) if (const uint8 *g = fine_glyph(d, mac_roman_to_unicode(*p))) adv += g[6];	// (the maps' names are Mac Roman: Everyone's curly quote)
	if (!adv) return true;
	const int asc = d[5], w = adv + 2 * PAD, h = d[5] + d[6], stride = (w + 7) & ~7;
	uint8 *m = rec_have(&d, s);
	if (!m) {
		if (!(m = rec_alloc((size_t) stride * h))) return true;
		memset(m, 0, (size_t) stride * h);
		const uint8 *bits = &d[0] + 10 + 12 * be16(&d[8]);
		int pen = PAD;
		for (const char *p = s; *p; p++) {
			const uint8 *g = fine_glyph(d, mac_roman_to_unicode(*p));
			if (!g) continue;
			const int gx = pen + (int8) g[2], gy = asc - (int8) g[3], gw = g[4], gh = g[5];
			const uint8 *b = bits + (((uint32) be16(g + 8) << 16) | be16(g + 10));
			for (int j = 0; j < gh; j++)
				for (int i = 0; i < gw; i++) {
					const int at = j * gw + i, a = ((at & 1) ? b[at >> 1] & 15 : b[at >> 1] >> 4) * 17, px = gx + i, py = gy + j;
					if (px < 0 || px >= w || py < 0 || py >= h) continue;
					uint8 &o = m[(size_t) py * stride + px];
					if (a > o) o = (uint8) a;
				}
			pen += g[6];
		}
		data_cache_hit_writeback(m, (unsigned long) stride * h);
		g_rec_masks->push_back({ m, &d, s });
	}
	const int left = x * k - PAD - (align < 0 ? adv : align == 0 ? adv / 2 : 0), top = baseline * k - asc;
	const uint8 *c = g_text_rgb ? g_text_rgb : gold ? k_gold : k_white;
	g_rec->push_back({ m, left + k, top + k, w, h, stride, 0, k == 2 });
	g_rec->push_back({ m, left, top, w, h, stride, (uint32_t) ((c[0] << 16) | (c[1] << 8) | c[2]), k == 2 });
	return true;
}
static bool rec_text_fine(const char *s, int x, int baseline, int align, bool gold, int size)	// (all in 320x240 pixels)
{
	const std::vector<uint8> *d = fine_font(size * 2);
	return d && rec_text_font(*d, 2, s, x, baseline, align, gold);
}
// RANDOM's question mark, centred on cx, cy: about 40 pixels tall at size 76 (the lobby), 25 at
// 48 (the map screen; their own font files, read when it's shown). False if it can't be
static std::vector<uint8> g_question;
static bool rec_question(int cx, int cy, int size)
{
	if (!g_rec) return false;
	const int k = g_spin_art == 2 ? 2 : 1;
	static int have;	// (kept while the menu's up: it was read again each step on the map screen)
	std::vector<uint8> &d = g_question;
	if (have != size * k || d.empty()) { have = size * k; if (!read_font(d, have)) return false; }
	const uint8 *g = fine_glyph(d, '?');
	return g && rec_text_font(d, k, "?", cx, cy + ((int8) g[3] - g[5] / 2) / k, 0, true);
}
// the huge, faint logo, into *g_rec's layers: first, so it's behind the words. Whatever isn't
// drawn of it yet is drawn now (8 MB: the main menu's got it ready, versus_preload)
static void lobby_logo_layer()
{
	if (!g_rec) return;
	const int k = g_spin_art == 2 ? 2 : 1;
	const auto &l = g_lobby_logo;
	if (!lobby_logo_draw(k, 10000) || !l.px) return;
	g_rec->push_back({ l.px, 160 * k - l.w / 2, 120 * k - l.h / 2, l.w, l.h, l.stride,
		(uint32_t) (255 - 255 * LOBBY_LOGO / 100) << 24 | (uint32_t) ((k_logo[0] << 16) | (k_logo[1] << 8) | k_logo[2]), k == 2, 1 });
}
// the pause menu's box (sdl2-n64's pause_box: see-through green, a lime outline, the top right
// corner cut off) as two layers, at 320x240: first, so it's behind the words
static void box_layers(int x, int y, int w, int h, int cut)
{
	const int stride = (w + 7) & ~7;
	for (int line = 0; g_rec && line < 2; line++) {
		uint8 *m = (uint8 *) memalign(16, (size_t) stride * h);
		if (!m) return;
		memset(m, 0, (size_t) stride * h);
		for (int j = 0; j < h; j++) {
			uint8 *r = m + (size_t) j * stride;
			const int end = j < cut ? w - cut + j : w - 1;	// (the row's last pixel: on the slant, then the right side)
			memset(r, line && j && j < h - 1 ? 0 : 255, end + 1);
			if (!line) continue;
			r[0] = r[end] = 255;
			if (j && j < cut) r[end - 1] = 92;	// (the slant smoothed, as there)
			if (j < cut - 1) r[end + 1] = 92;
		}
		data_cache_hit_writeback(m, (unsigned long) stride * h);
		g_rec_masks->push_back({ m, nullptr, "" });
		g_rec->push_back({ m, x, y, w, h, stride, line ? 0x00FF00u : (uint32_t) (255 - 168) << 24 | 0x004808u });
	}
}
static void text(const char *s, int x, int baseline, int align, bool gold, int size = 11)
{
	if (g_rec && g_spin_art == 2 && rec_text_fine(s, x, baseline, align, gold, size)) return;
	font_info *f = font(size);
	if (!f) return;
	if (align < 0) x -= text_width(s, f, 0);
	else if (align == 0) x -= text_width(s, f, 0) / 2;
	if (g_rec) { rec_text(s, x, baseline, gold, f); return; }
	draw_text(g_comp, s, x + 1, baseline + 1, SDL_MapRGB(g_comp->format, 0, 0, 0), f, 0);
	const uint32 c = g_text_rgb ? SDL_MapRGB(g_comp->format, g_text_rgb[0], g_text_rgb[1], g_text_rgb[2]) : gold ? SDL_MapRGB(g_comp->format, 232, 176, 24) : SDL_MapRGB(g_comp->format, 236, 236, 236);
	draw_text(g_comp, s, x, baseline, c, f, 0);
}

// blends a text mask in colour rgb into px (320x240), with a black shadow one
// pixel down and right; dy moves it up or down (the credits' scroll)
static void blit_mask(uint16 *px, int pitch, const text_mask &t, int dy, const uint8 *rgb)
{
	static const uint8 black[3] = { 0, 0, 0 };
	for (int pass = 0; pass < 2; pass++) {
		const int ox = t.x + (pass ? 0 : 1), oy = t.y + dy + (pass ? 0 : 1);
		const uint8 *c = pass ? rgb : black;
		const int cr = c[0] >> 3, cg = c[1] >> 3, cb = c[2] >> 3;
		for (int yy = 0; yy < t.h; yy++) {
			const int y = oy + yy;
			if (y < 0 || y >= 240) continue;
			uint16 *row = (uint16 *) ((uint8 *) px + y * pitch);
			const uint8 *m = t.m + yy * stride_of(t);
			for (int xx = 0; xx < t.w; xx++) {
				const int a = m[xx], x = ox + xx;
				if (!a || x < 0 || x >= 320) continue;
				const uint16 p = row[x];
				int r = (p >> 11) & 31, g = (p >> 6) & 31, b = (p >> 1) & 31;
				r += ((cr - r) * a + 128) >> 8; g += ((cg - g) * a + 128) >> 8; b += ((cb - b) * a + 128) >> 8;
				row[x] = (uint16) ((r << 11) | (g << 6) | (b << 1) | 1);
			}
		}
	}
}

// the main menu's items: one column on the left, beside the logo
static const struct { int item; const char *label; int x, y; bool right; } k_items[] = {
	{ iNewGame,     "NEW GAME",    35, 116, false },
	{ iLoadGame,    "CONTINUE",    35, 131, false },
	{ iGatherGame,  "VERSUS",      35, 146, false },
#ifndef N64_GAME_M1	// (its maps and monsters are Marathon 2's)
	{ iJoinGame,    "SURVIVAL",    35, 161, false },	// (the lobby, set to Survival: n64_lobby_survival)
	{ iPreferences, "OPTIONS",     35, 176, false },
	{ iCheats,      "CHEATS",      35, 191, false },
	{ iCredits,     "CREDITS",     35, 206, false },
#else
	{ iPreferences, "OPTIONS",     35, 161, false },
	{ iCheats,      "CHEATS",      35, 176, false },
	{ iCredits,     "CREDITS",     35, 191, false },
#endif
};

// row y of a picture w pixels wide at offset off in Menu.n64, into dst (native
// order); the file is opened for the screen being composed (menu_rows_done)
static SDL_RWops *g_rows_f;
static bool menu_row(size_t off, int w, int y, uint16 *dst)
{
	if (!off) return false;
	if (!g_rows_f && !(g_rows_f = SDL_RWFromFile("rom:/Menu.n64", "rb"))) return false;
	if (SDL_RWseek(g_rows_f, (Sint64) (off + (size_t) y * w * 2), RW_SEEK_SET) < 0) return false;
	if (SDL_RWread(g_rows_f, dst, 2, w) != (size_t) w) return false;
	for (int x = 0; x < w; x++) dst[x] = be16((const uint8 *) &dst[x]);
	return true;
}
static void menu_rows_done() { if (g_rows_f) { SDL_RWclose(g_rows_f); g_rows_f = NULL; } }

/* ------------------------------------------- the main menu's turning background
 * Spin.n64 (tools/bake_menu.py): a square picture (8-bit, its own 256
 * colours) that the RDP draws turned a little more each frame (sdl2-n64's
 * sdl_n64_present_spin), the title over it (RGBA), then the logo and the
 * items as text layers. One turn in SPIN_SECONDS. SpinL.n64 is the same at
 * twice the size, for a 640x480 screen; if there's no memory for it (never
 * tried without the Expansion Pak), Spin.n64; and if there's none for that,
 * the background is still (the picture's middle).
 * 4 MB: the colours, the picture and the title are one block (g_spin_tlut its
 * start), at the end of the biggest free piece: levels need that whole again.
 * No g_base while it turns: the still copies are composed in g_comp. */
#define SPIN_SECONDS 240.0f
static void spin_free()
{
	sdl_n64_spin_done();
	if (g_spin_pix) rspq_wait();	// (as free_masks: the last frame may still be reading them)
	if (!n64_low_ram) { free(g_spin_pix); free(g_spin_title); }
	free(g_spin_tlut); free(g_logo_mask);
	g_spin_pix = g_spin_title = g_logo_mask = nullptr; g_spin_tlut = nullptr;
	for (auto &t : g_labels_fine) free((void *) t.m);
	g_labels_fine.clear(); g_spin_art = 1;
	for (auto &d : g_fine_font) std::vector<uint8>().swap(d);
	std::vector<uint8>().swap(g_question);
	g_spin_tried = false; g_spin_last_ms = 0; g_last_kind = -1;
}
// the logo (as draw_logo draws it) as a coverage mask over its own box, for the RDP
static void make_logo_mask(float opacity)
{
	float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
	std::vector<std::vector<float>> faces = g_faces;	// (at the art's size)
	for (auto &f : faces) for (auto &p : f) p *= g_spin_art;
	for (auto &f : faces)
		for (size_t i = 0; i + 1 < f.size(); i += 2) { x0 = fminf(x0, f[i]); x1 = fmaxf(x1, f[i]); y0 = fminf(y0, f[i + 1]); y1 = fmaxf(y1, f[i + 1]); }
	if (x0 > x1) return;
	const int bx = (int) floorf(x0), by = (int) floorf(y0), w = (int) ceilf(x1) - bx + 1, h = (int) ceilf(y1) - by + 1;
	const int stride = (w + 7) & ~7;
	uint8 *m = (uint8 *) memalign(16, (size_t) stride * h);
	if (!m) return;
	memset(m, 0, (size_t) stride * h);
	std::vector<float> cov(w), xs;
	for (int y = 0; y < h; y++) {
		std::fill(cov.begin(), cov.end(), 0.0f);
		for (int sub = 0; sub < 4; sub++) {
			const float sy = by + y + (sub + 0.5f) / 4;
			for (auto &f : faces) {
				xs.clear();
				const int n = (int) f.size() / 2;
				for (int i = 0; i < n; i++) {
					const float ax = f[2 * i] - bx, ay = f[2 * i + 1], bxx = f[2 * ((i + 1) % n)] - bx, byy = f[2 * ((i + 1) % n) + 1];
					if ((ay <= sy) != (byy <= sy)) xs.push_back(ax + (sy - ay) / (byy - ay) * (bxx - ax));
				}
				std::sort(xs.begin(), xs.end());
				for (size_t i = 0; i + 1 < xs.size(); i += 2) {
					const float a = fmaxf(xs[i], 0), b = fminf(xs[i + 1], (float) w);
					if (b <= a) continue;
					const int ia = (int) a, ib = (int) b;
					if (ia == ib) cov[ia] += (b - a) / 4;
					else {
						cov[ia] += (ia + 1 - a) / 4;
						for (int x = ia + 1; x < ib; x++) cov[x] += 0.25f;
						if (ib < w) cov[ib] += (b - ib) / 4;
					}
				}
			}
		}
		for (int x = 0; x < w; x++) m[(size_t) y * stride + x] = (uint8) lroundf(fminf(cov[x], 1.0f) * opacity * 255);
	}
	data_cache_hit_writeback(m, (unsigned long) stride * h);
	g_logo_mask = m; g_logo_x = bx; g_logo_y = by; g_logo_w = w; g_logo_h = h;
}
static bool spin_read(const char *file, const char *magic, int art)
{
	SDL_RWops *f = SDL_RWFromFile(file, "rb");
	if (!f) return false;
	uint8 h[8];
	bool ok = SDL_RWread(f, h, 1, 8) == 8 && !memcmp(h, magic, 4);
	const int w = ok ? be16(h + 4) : 0, hh = ok ? be16(h + 6) : 0;
	ok = ok && w >= 320 * art && hh >= 240 * art && w <= 1024 && hh <= 1024;
	const Sint64 len = SDL_RWsize(f);
	const size_t tat = (512 + (size_t) w * hh + 15) & ~(size_t) 15;	// 4 MB: where the title is in the one block
	const size_t left = ok && len > 0 ? (size_t) len - std::min((size_t) len, 8 + 512 + (size_t) w * hh + 8) : 0;	// (all that's after its place and size)
	uint16 *tl = ok ? (uint16 *) (n64_low_ram ? sdl_n64_alloc_high(tat + left) : memalign(16, 512)) : nullptr;
	uint8 *px = !ok ? nullptr : n64_low_ram ? (tl ? (uint8 *) tl + 512 : nullptr) : (uint8 *) memalign(16, (size_t) w * hh);
	ok = ok && tl && px && SDL_RWread(f, tl, 1, 512) == 512 && SDL_RWread(f, px, 1, (size_t) w * hh) == (size_t) w * hh;
	uint8 th[8];
	ok = ok && SDL_RWread(f, th, 1, 8) == 8;
	const int tx = ok ? be16(th) : 0, ty = ok ? be16(th + 2) : 0, tw = ok ? be16(th + 4) : 0, tth = ok ? be16(th + 6) : 0;
	uint8 *title = ok && tw > 0 && tth > 0 && tw <= 320 * art && tth <= 240 * art && (!n64_low_ram || (size_t) tw * tth * 4 <= left) ?
		(n64_low_ram ? (uint8 *) tl + tat : (uint8 *) memalign(16, (size_t) tw * tth * 4)) : nullptr;
	ok = ok && title && SDL_RWread(f, title, 4, (size_t) tw * tth) == (size_t) tw * tth;
	if (ok && art == 2) {	// the labels (short of one, the 320x240 ones are used)
		size_t at = 8 + 512 + (size_t) w * hh + 8 + (size_t) tw * tth * 4;
		uint8 b[10];
		int n = SDL_RWread(f, b, 1, 2) == 2 ? be16(b) : 0; at += 2;
		for (; n > 0; n--) {
			if (SDL_RWread(f, b, 1, 10) != 10) break;
			at += 10;
			text_mask t;
			t.id = b[0]; t.x = (int16) be16(b + 2); t.y = (int16) be16(b + 4); t.w = be16(b + 6); t.h = be16(b + 8);
			const size_t pad = ((at + 7) & ~(size_t) 7) - at, bytes = (size_t) stride_of(t) * t.h;
			uint8 *m = (uint8 *) memalign(16, bytes ? bytes : 8);
			if (!m) break;
			if ((pad && SDL_RWread(f, b, 1, pad) != pad) || SDL_RWread(f, m, 1, bytes) != bytes) { free(m); break; }
			at += pad + bytes;
			data_cache_hit_writeback(m, bytes);
			t.m = m;
			g_labels_fine.push_back(t);
		}
		if (n > 0) { for (auto &t : g_labels_fine) free((void *) t.m); g_labels_fine.clear(); }
	}
	SDL_RWclose(f);
	if (!ok) { free(tl); if (!n64_low_ram) { free(px); free(title); } return false; }
	data_cache_hit_writeback(tl, 512);	// (the N64 is big-endian: as baked)
	data_cache_hit_writeback(px, (unsigned long) w * hh);
	data_cache_hit_writeback(title, (unsigned long) tw * tth * 4);
	g_spin_tlut = tl; g_spin_pix = px; g_spin_title = title;
	g_spin_art = art;
	g_spin_w = w; g_spin_h = hh; g_spin_tx = tx; g_spin_ty = ty; g_spin_tw = tw / art; g_spin_th = tth / art;
	make_logo_mask(0.92f);	// (as draw_logo draws it on the menu: a little see-through)
	return true;
}
static bool spin_load()
{
	if (g_spin_pix) return true;
	if (g_spin_tried) return false;
	g_spin_tried = true;
	if (!load()) return false;
	if (n64_low_ram) {
#ifdef N64_GAME_M1
		// (the title screen's picture first: with it there, 96 KB was the longest piece, and the stars stood still)
		if (g_base) { SDL_FreeSurface(g_base); g_base = NULL; g_base_kind = -1; }
#endif
		if (!spin_read("rom:/Spin.n64", "N6SB", 1)) return false;
		if (g_base) { SDL_FreeSurface(g_base); g_base = NULL; }
		return true;
	}
	return spin_read("rom:/SpinL.n64", "N6SL", 2) || spin_read("rom:/Spin.n64", "N6SB", 1);
}
// 4 MB, a game just gone (n64_game_gone): the turning background first, while the
// biggest free piece is whole (the menus' screens after it fit in the smaller ones)
void n64_menu_reload() { if (n64_low_ram) spin_load(); }
// back from a game, 4 MB: the turning background (229 KB) and the menu's two
// pictures (150 KB each), the biggest first, while there are still pieces that size. Left until the menu is drawn, the music's few bytes
// could land in the middle of the last one (seen after Infinity's bigger levels).
void n64_ensure_intro_buffer();	// screen.cpp
void n64_menu_reserve()
{
	if (!n64_low_ram) return;
	spin_load();
	// (the menu can't do without the two; without the background turning it can:
	// tried again after them, n64_menu_reload)
	if (sdl_n64_largest_free_kb() < 156) spin_free();
	n64_ensure_intro_buffer();
	if (!g_comp && sdl_n64_largest_free_kb() < 156) spin_free();
	if (!g_comp) g_comp = SDL_CreateRGBSurface(SDL_SWSURFACE, 320, 240, 16, 0xF800, 0x07C0, 0x003E, 0);
}
// the turned picture into a 320x240 RGBA5551 buffer, by the CPU (nearest
// pixel), with the title over it: the still frame the fades and the
// highlight's redraws use, the same as the RDP's frame at that angle
static void spin_compose(uint16 *px, int pitch, bool with_title = true)
{
	const int art = g_spin_art;
	const float c = cosf(g_spin_angle) * art, sn = sinf(g_spin_angle) * art, hu = g_spin_w * 0.5f, hv = g_spin_h * 0.5f;
	for (int y = 0; y < 240; y++) {
		uint16 *row = (uint16 *) ((uint8 *) px + y * pitch);
		const float dy = y + 0.5f - 120.f;
		float u = hu + (0.5f - 160.f) * c + dy * sn, v = hv - (0.5f - 160.f) * sn + dy * c;
		for (int x = 0; x < 320; x++, u += c, v -= sn) {
			int iu = (int) u, iv = (int) v;
			if (iu < 0) iu = 0; else if (iu >= g_spin_w) iu = g_spin_w - 1;
			if (iv < 0) iv = 0; else if (iv >= g_spin_h) iv = g_spin_h - 1;
			row[x] = g_spin_tlut[g_spin_pix[(size_t) iv * g_spin_w + iu]];
		}
	}
	for (int j = 0; with_title && j < g_spin_th && g_spin_ty + j < 240; j++) {	// the title
		uint16 *row = (uint16 *) ((uint8 *) px + (g_spin_ty + j) * pitch);
		const uint8 *t = g_spin_title + (size_t) (j * art) * (g_spin_tw * art) * 4;
		for (int i = 0; i < g_spin_tw && g_spin_tx + i < 320; i++, t += 4 * art) {
			const int a = t[3];
			if (!a) continue;
			uint16 &p = row[g_spin_tx + i];
			int r = (p >> 11) & 31, g = (p >> 6) & 31, b = (p >> 1) & 31;
			r += (((t[0] >> 3) - r) * a + 128) >> 8; g += (((t[1] >> 3) - g) * a + 128) >> 8; b += (((t[2] >> 3) - b) * a + 128) >> 8;
			p = (uint16) ((r << 11) | (g << 6) | (b << 1) | 1);
		}
	}
	g_base_angle = g_spin_angle;
}
bool n64_menu_spin_showing_any() { return g_spin_pix && (g_last_kind == 1100 || g_last_kind >= CREDITS_BASE); }	// (interface.cpp: the menu or the credits, turning)
bool n64_menu_still_wanted = true;	// interface.cpp: false for a cut (no fade): n64_menu_draw needn't make the still copy
static uint32 g_items_fade_from;	// the menu's items fading in since (0: not)
void n64_menu_items_fade_in() { g_items_fade_from = SDL_GetTicks() | 1; }	// interface.cpp: back from the credits
static bool g_logo_fades_in;	// ...and the title and the logo with them (after Survival's game over, which has neither)
static bool g_spin_leaving;	// the menu fading out (interface_fade_out): its fade's frames turning, but none after it
bool n64_menu_spin_showing()	// screen.cpp: the main menu is up, turning (its frames are ours)
{
	return g_last_kind == 1100 && g_spin_pix;
}
bool n64_menu_spin_live() { return n64_menu_spin_showing() && !g_spin_leaving; }	// (...and not on its way out)
void n64_menu_spin_leaving(bool on) { g_spin_leaving = on; }
// the background turned on by the time since the last frame (any of the
// screens over it: it keeps turning from one to the next)
static void spin_advance()
{
	const uint32 now = SDL_GetTicks();
	if (g_spin_last_ms) {
		uint32 dt = now - g_spin_last_ms;
		if (dt > 100) dt = 100;
		g_spin_angle += dt * (6.2831853f / (SPIN_SECONDS * 1000.0f));
		if (g_spin_angle > 6.2831853f) g_spin_angle -= 6.2831853f;
	}
	g_spin_last_ms = now;
}
// a frame of one of the screens over it: the background, the layers, a picture, black over it all (0-255)
// (img_k: 320x240 pixels to one of the picture's)
static void spin_present(const std::vector<sdl_n64_text_layer> &l, bool with_title, const uint16 *img, int ix, int iy, int iw, int ih, int istride, int black, float img_k)
{
	spin_advance();
	if (n64_low_ram) {
		if (!g_comp) g_comp = SDL_CreateRGBSurface(SDL_SWSURFACE, 320, 240, 16, 0xF800, 0x07C0, 0x003E, 0);
		sdl_n64_spin_buffer(g_comp ? (uint16_t *) g_comp->pixels : nullptr);
	}
	sdl_n64_present_spin(g_spin_pix, g_spin_tlut, g_spin_w, g_spin_h, g_spin_art, g_spin_angle,
		with_title ? g_spin_title : nullptr, g_spin_tx, g_spin_title_y != -10000 ? g_spin_title_y : g_spin_ty, g_spin_tw * g_spin_art, g_spin_th * g_spin_art, 1.f / g_spin_art, l.data(), (int) l.size(),
		img, ix, iy, iw, ih, istride, img_k, black);
}
// the same for a screen whose words (and picture) stay as they are till the next rec_begin: only what
// the background's new lines touch is drawn again, so it turns as smoothly as the main menu's
static void spin_present_still(const std::vector<sdl_n64_text_layer> &l, const uint16 *img, int ix, int iy, int iw, int ih, int istride, int black, float img_k = 1.f)
{
	sdl_n64_spin_words = g_rec_times;
	spin_present(l, false, img, ix, iy, iw, ih, istride, black, img_k);
	sdl_n64_spin_words = 0;
}
// a frame of the main menu, its background turned on by the time since the
// last; black: a fade's black over it (0-255)
static void versus_preload(int highlight);
void n64_menu_spin_frame_black(int highlight, int black);
void n64_menu_spin_frame(int highlight) { n64_menu_spin_frame_black(highlight, 0); }
void n64_menu_spin_frame_black(int highlight, int black)
{
	if (g_last_kind != 1100 || !spin_load()) return;
	static std::vector<sdl_n64_text_layer> layers;
	layers.clear();
	uint32_t clear = 0;	// the items fading in (back from the credits): how see-through, in the top byte
	if (g_items_fade_from) {
		const uint32 t = SDL_GetTicks() - g_items_fade_from;
		if (t >= ITEMS_FADE_MS) g_items_fade_from = 0;
		else { const float f = (float) t / ITEMS_FADE_MS, e = f * f * (3 - 2 * f); clear = (uint32_t) lroundf(255 * (1 - e)) << 24; }
	}
	if (!g_items_fade_from) g_logo_fades_in = false;
	if (g_logo_mask)
		layers.push_back({ g_logo_mask, g_logo_x, g_logo_y, g_logo_w, g_logo_h, (g_logo_w + 7) & ~7, (uint32_t) ((k_logo[0] << 16) | (k_logo[1] << 8) | k_logo[2]) | (g_logo_fades_in ? clear : 0), g_spin_art == 2 });
	push_labels(layers, highlight, clear);
	sdl_n64_spin_title_clear = g_logo_fades_in ? clear >> 24 : 0;
	spin_present(layers, true, nullptr, 0, 0, 0, 0, 0, black);
	sdl_n64_spin_title_clear = 0;
	if (!black && !g_items_fade_from) versus_preload(highlight);
}

// The title screen at 640x480 (8 MB; else its 320x240 picture is shown): the
// menu's large title, at the size and place of the small one, on black, and
// the logo in the model's own colour. Before it, the Bungie splash
enum { BUNGIE_KIND = 999, TITLE_KIND = 1000 };	// (n64_menu_draw's BUNGIE, TITLE)
static void fine_picture_load(fine_picture &pic)
{
	if (n64_low_ram || pic.px || !pic.w || (pic.w & 3)) return;
	const size_t bytes = (size_t) pic.w * pic.h * 2;
	SDL_RWops *f = SDL_RWFromFile("rom:/MenuL.n64", "rb");
	uint16 *p = f ? (uint16 *) memalign(16, bytes) : nullptr;
	if (p && (SDL_RWseek(f, (Sint64) pic.off, RW_SEEK_SET) < 0 || SDL_RWread(f, p, 1, bytes) != bytes)) { free(p); p = nullptr; }
	if (f) SDL_RWclose(f);
	if (p) data_cache_hit_writeback(p, (unsigned long) bytes);
	pic.px = p;
}
bool n64_menu_title_showing() { return (g_last_kind == BUNGIE_KIND && g_splash.px) || (g_last_kind == TITLE_KIND && g_title_fine.px && g_logo_mask && g_spin_art == 2); }
void n64_menu_title_gone() { if (g_last_kind == BUNGIE_KIND || g_last_kind == TITLE_KIND) g_last_kind = -1; }	// paint_window_black: its picture blanked
void n64_menu_title_frame(int black)
{
	if (!n64_menu_title_showing()) return;
	if (g_last_kind == BUNGIE_KIND) {
		const fine_picture &p = g_splash;
		sdl_n64_present_spin(nullptr, nullptr, 0, 0, 2, 0.f, nullptr, 0, 0, 0, 0, 1.f, nullptr, 0,
			p.px, p.x / 2, p.y / 2, p.w, p.h, p.w * 2, 0.5f, black);
		return;
	}
	static std::vector<sdl_n64_text_layer> layers;
	layers.clear();
	if (g_logo_mask) {
		auto c = [](int v) { v = v * 100 / 92; return (uint32_t) (v > 255 ? 255 : v); };	// (the mask is the menu's, a little see-through: made up for)
		layers.push_back({ g_logo_mask, g_logo_x, g_logo_y, g_logo_w, g_logo_h, (g_logo_w + 7) & ~7, (c(g_logo_rgb[0]) << 16) | (c(g_logo_rgb[1]) << 8) | c(g_logo_rgb[2]), 1 });
	}
	const fine_picture &p = g_title_fine;
	sdl_n64_present_spin(nullptr, nullptr, 0, 0, 2, 0.f, nullptr, 0, 0, 0, 0, 1.f, layers.data(), (int) layers.size(),
		p.px, p.x / 2, p.y / 2, p.w, p.h, p.w * 2, 0.5f, black);
}

// draws picture `pict` (1000: title, 1100/1101: menu, 1400 on: credits) into
// dst (the 640x480 menu buffer); highlight is the main menu's highlighted item,
// or -1. The parts that don't change (background, title, logo; the credits'
// text) are composed once per screen into g_base. Moving the menu highlight
// (draw_button: a clipped redraw) redraws and doubles only the items' column.
bool n64_menu_draw(int pict, SDL_Surface *dst, int highlight)
{
	if (!n64_menu_handles(pict) || !dst || dst->format->BytesPerPixel != 2) {
		if (g_last_kind == TITLE_KIND || g_last_kind == BUNGIE_KIND) g_last_kind = -1;	// (another picture over the title: n64_menu_title_showing)
		return false;
	}
	auto make = [&]() { return SDL_CreateRGBSurface(SDL_SWSURFACE, 320, 240, 16, dst->format->Rmask, dst->format->Gmask, dst->format->Bmask, 0); };
	if (!g_comp) g_comp = make();
	if (!g_comp) return false;
	// screens: BUNGIE, TITLE (1000, or 1001 after the splash), 1100 (menu), 1400 (credits)
	enum { BUNGIE = 999, TITLE = 1000 };
	const int kind = pict == 1101 ? 1100 : pict == 1001 ? TITLE : (pict == 1000 && g_bungie_off) ? BUNGIE : pict;
	extern bool draw_clip_rect_active;	// set while a menu button is redrawn
	const bool highlight_only = draw_clip_rect_active && kind == 1100 && g_base_kind == kind && !(g_spin_pix && g_base_angle != g_spin_angle);	// (turned since: all of it)
	const bool clip = draw_clip_rect_active;
	draw_clip_rect_active = false;	// (our text isn't clipped to the button)
	const bool same = dst->format->Gmask == 0x07C0;	// RGBA5551, as baked

	g_last_kind = kind;
	if (kind != 1100) { map_cache_free(); lobby_logo_free(); }	// (Versus' things got ready on the main menu: the credits need room too)
	if (kind == BUNGIE && same) fine_picture_load(g_splash); else drop_fine_picture(g_splash);	// (faded out: done with)
	if (kind == TITLE && same) fine_picture_load(g_title_fine); else drop_fine_picture(g_title_fine);
	if (kind == 1100) g_spin_leaving = false;	// (the menu drawn again: it's up)
	const bool spin = (kind == 1100 || kind >= CREDITS_BASE) && same && spin_load();	// (the main menu and the credits, their background turning)
	SDL_Surface *base = g_base;
	if (spin && n64_low_ram) base = g_comp;	// (4 MB: composed anew each time, the turning frames are drawn there too)
	else if (!g_base && n64_low_ram && kind == 1100 && sdl_n64_largest_free_kb() < 160) base = g_comp;	// (no room for either: a still background, composed anew each time)
	else if (!g_base) { base = g_base = make(); g_base_kind = -1; }
	if (!base) { draw_clip_rect_active = clip; return false; }
	if (spin && !n64_menu_still_wanted && (kind == 1100 || kind >= CREDITS_BASE)) {
		// a cut between the menu and the credits (interface.cpp), both turning:
		// the RDP draws them, and no still copy's wanted (no fade). (Turning it
		// by the CPU, twice, held up leaving the credits.) Made when a fade wants it
		g_base_kind = kind; g_base_angle = -1.0f;
		draw_clip_rect_active = clip;
		return true;
	}
	if (spin && kind == 1100 && clip) {	// (whatever g_base holds: back from Options or Cheats, the first move used to make the still copy)
		// the highlight moved, the menu turning: the RDP's next frame shows it
		// (draw_intro_screen, straight after: one frame, not one per button
		// redrawn). The still copy (turning it by the CPU took long enough to
		// stutter) is made again only for a fade (interface_fade_out)
		draw_clip_rect_active = clip;
		return true;
	}
	if (g_base_kind != kind || base == g_comp || (spin && g_base_angle != g_spin_angle)) {	// compose the screen's unchanging parts
		uint16 *px = (uint16 *) base->pixels;
		const int pitch = base->pitch;
		auto put = [&](uint16 *row, int x, uint16 p) {
			if (same) row[x] = p;
			else row[x] = (uint16) SDL_MapRGB(base->format, ((p >> 11) & 31) << 3, ((p >> 6) & 31) << 3, ((p >> 1) & 31) << 3);
		};
		static uint16 line[640];
		if (kind == BUNGIE) {	// the Bungie splash
			const int bw = std::min(g_bungie_w, 640);
			for (int y = 0; y < 240; y++) {
				uint16 *row = (uint16 *) ((uint8 *) px + y * pitch);
				const bool have = y < g_bungie_h && menu_row(g_bungie_off, bw, y, line);
				for (int x = 0; x < 320; x++) put(row, x, have && x < bw ? line[x] : 1);
			}
		} else if (kind == TITLE) {	// the title, on black
			if (same && !n64_low_ram) spin_load();	// (8 MB: at 640x480, n64_menu_title_frame; the menu's pictures, which are next, have it)
			SDL_FillRect(g_base, NULL, SDL_MapRGB(g_base->format, 0, 0, 0));
			const int tw = std::min(g_tw, 640);
			for (int y = 0; y < g_th && g_ty + y < 240; y++) {
				uint16 *row = (uint16 *) ((uint8 *) px + (g_ty + y) * pitch);
				if (!menu_row(g_title_off, tw, y, line)) continue;
				for (int x = 0; x < tw && g_tx + x < 320; x++) put(row, g_tx + x, line[x]);
			}
		} else if (spin) {	// the turning background where it's got to (the menu: the title over it)
			spin_compose(px, pitch, kind == 1100);
		} else {
			const bool strip = kind < CREDITS_BASE;	// the menu has the title strip; the credits don't
			const int bw = std::min(g_bw, 640);
			for (int y = 0; y < 240 && y < g_bh; y++) {
				uint16 *row = (uint16 *) ((uint8 *) px + y * pitch);
				const bool ok = strip && y < g_strip_h ? menu_row(g_strip_off, bw, y, line) : menu_row(g_bg_off, bw, y, line);
				if (!ok) continue;
				if (same) memcpy(row, line, (size_t) std::min(320, bw) * 2);
				else for (int x = 0; x < 320 && x < bw; x++) put(row, x, line[x]);
			}
		}
		menu_rows_done();
		if (kind < CREDITS_BASE && kind != BUNGIE && same)
			// on the main menu: the menu's gold (as its highlighted item), a
			// little see-through; on the title, the model's own colour
			if (kind == 1100) draw_logo(px, pitch, 320, 240, 0.92f, k_logo);
			else draw_logo(px, pitch, 320, 240, 1.0f);
		g_base_kind = kind;
	}

	// the area to redraw: everything, or for a highlight change the items' column
	int x0 = 0, x1 = 320, y0 = 0, y1 = 240;
	if (highlight_only) {
		y0 = 240; y1 = 0; x1 = 0;
		for (auto &it : k_items) {
			y0 = std::min(y0, it.y - 14); y1 = std::max(y1, it.y + 5);
			x1 = std::max(x1, it.x + 120);
		}
		y0 = std::max(y0, 0); y1 = std::min(y1, 240); x1 = std::min(x1, 320);
	}
	const int pitch = g_comp->pitch;
	for (int y = y0; y < y1 && base != g_comp; y++)
		memcpy((uint8 *) g_comp->pixels + y * pitch + x0 * 2, (const uint8 *) g_base->pixels + y * g_base->pitch + x0 * 2, (size_t) (x1 - x0) * 2);
	uint16 *cpx = (uint16 *) g_comp->pixels;
	if (kind == 1100) {	// white, the highlighted item gold
		if (!g_labels.empty())
			for (auto &t : g_labels)	// (greyed out: an item that can't be chosen now, e.g. Continue with no save)
				if (const int item = label_item(t.id)) blit_mask(cpx, pitch, t, 0, !enabled_item((short) item) ? k_grey : item == highlight ? k_gold : k_white);
		else	// (a Menu.n64 without the labels: Aleph One's text drawing)
			for (auto &it : k_items) text(it.label, it.x, it.y, it.right ? -1 : 1, it.item == highlight);
	}
	if (kind >= CREDITS_BASE) {	// the credits, where they've scrolled to: white names under gold headings
		const int dy = 240 - (int) g_scroll;
		for (auto &t : g_credits)
			if (t.y + dy + t.h >= 0 && t.y + dy < 240) blit_mask(cpx, pitch, t, dy, t.id ? k_gold : k_white);
	}
	draw_clip_rect_active = clip;

	const uint16 *px = (const uint16 *) g_comp->pixels;
	if (dst->w == 320 && dst->h == 240) {	// the menus are 320x240 (screen.cpp): straight across
		for (int y = y0; y < y1; y++)
			memcpy((uint8 *) dst->pixels + y * dst->pitch + x0 * 2, (const uint8 *) px + y * pitch + x0 * 2, (size_t) (x1 - x0) * 2);
		return true;
	}
	// else doubled into a 640x480 buffer, centred if it's bigger
	const int ox = (dst->w - 640) / 2 > 0 ? (dst->w - 640) / 2 : 0, oy = (dst->h - 480) / 2 > 0 ? (dst->h - 480) / 2 : 0;
	for (int y = y0; y < y1 && 2 * y + 1 + oy < dst->h; y++) {
		const uint16 *s = (const uint16 *) ((const uint8 *) px + y * pitch);
		uint32 *d0 = (uint32 *) ((uint8 *) dst->pixels + (2 * y + oy) * dst->pitch) + ox / 2;
		uint32 *d1 = (uint32 *) ((uint8 *) dst->pixels + (2 * y + 1 + oy) * dst->pitch) + ox / 2;
		for (int x = x0; x < x1 && 2 * x + 1 + ox < dst->w; x++) { const uint32 v = ((uint32) s[x] << 16) | s[x]; d0[x] = v; d1[x] = v; }
	}
	return true;
}

/* ======================================================= the versus lobby
 * From the main menu's VERSUS: the other controllers press Start or A to join, and
 * Start again (or B) to leave; any player in picks the game type, map and limits
 * (no monsters) with the D-pad or stick, and starts the match on START MATCH
 * with A; EXIT (A) or holding B on controller 1 backs out. C-left/right picks
 * that player's suit colour, of the ones nobody else in has; with TEAMS on,
 * their side, red or blue (each needs a player). RANDOM, the last map in the
 * list, is any of them but the one just played. A on MAP shows them all
 * (map_screen).
 * A on GAME, TIME LIMIT or KILL LIMIT lists its choices (list_screen); on
 * MOTION SENSOR or TEAMS it switches them.
 * The vanilla game types, each offered on the maps made for it (the map
 * file's entry flags: tools/bake_menu.py). Drawn at 320x240 on the menu's
 * background, presented by the RDP; redrawn only when something changes. */
#include "map.h"
#include "player.h"
#include "network_games.h"
#include "Music.h"
#include "n64_versus.h"
#include "n64_names.h"
extern int n64_player_port[8];	// Misc/vbl.cpp: each player's controller
extern "C" int n64_demo;	// interface.cpp: the menu's demo
#include "n64_infection.h"
#include "n64_gun_game.h"
#include "n64_survival.h"
#include "n64_bots.h"
#include "n64_cheats.h"
extern "C" {
int sdl_n64_pad_state(int port, uint32_t *buttons, int *sx, int *sy);	// sdl2-n64
void sdl_n64_text_screen(const char *const *lines, const int *gold, int n);
extern int sdl_n64_text_logo;	// ...with the faint logo behind it
void sdl_n64_idle(void);	// sdl2-n64: keeps the watchdog and the sound going on a still screen
void sdl_n64_poll_pads(void);
void sdl_n64_audio_pump(void);
extern int n64_dpad_move, n64_colourblind;	// ...how a controller moves: the stick or the D-pad (a bit each)
}
enum { PAD_A = 1, PAD_B = 2, PAD_Z = 4, PAD_START = 8, PAD_DU = 16, PAD_DD = 32, PAD_DL = 64, PAD_DR = 128, PAD_L = 256, PAD_R = 512, PAD_CU = 1024, PAD_CD = 2048, PAD_CL = 4096, PAD_CR = 8192 };
// the suits' eight colours (the player collection's, in its order), as text: the darker ones lightened, to read on the background
enum { SUITS = 8 };
static const uint8 k_suit[SUITS][3] = { { 90, 145, 215 }, { 255, 56, 56 }, { 216, 48, 136 }, { 255, 255, 0 },	// slate, red, violet, yellow
	{ 240, 240, 240 }, { 246, 112, 16 }, { 88, 80, 255 }, { 0, 224, 0 } };	// white, orange, blue, green

static const struct { int type; const char *name; int entry_flag; } k_game_types[] = {
	{ _game_of_kill_monsters,      "EVERY MAN FOR HIMSELF",  0x04 },	// carnage maps
	{ _game_of_king_of_the_hill,   "KING OF THE HILL",       0x10 },
	{ _game_of_kill_man_with_ball, "KILL THE MAN WITH BALL", 0x08 },
	{ _game_of_tag,                "TAG",                    0x04 },
	{ N64_GAME_INFECTION,          "INFECTION",              0x04 },	// (the user's idea: src/infection_n64.cpp)
	{ N64_GAME_FAT_KID,            "INFECTION - FAT KID",    0x04 },
	{ N64_GAME_PREDATOR,           "PREDATOR",               0x04 },
	{ N64_GAME_GUN_GAME,           "GUN GAME",               0x04 },	// (the user's: src/gun_game_n64.cpp)
	{ _game_of_cooperative_play,   "SURVIVAL",               SURVIVAL_MAPS },	// (one player: src/survival_n64.cpp)
};	// (co-op is the campaign with a second controller dropping in, not here)
static const int k_times[] = { 0, 5, 10, 15, 20, 30 };	// minutes
static const int k_kills[] = { 0, 5, 10, 15, 25, 50 };
#define COUNT(a) ((int) (sizeof a / sizeof a[0]))

static const char *game_type_name(int type)
{
	for (auto &g : k_game_types) if (g.type == type) return g.name;
	return "VERSUS";
}

// a map's name in capitals, as the menu's other words (Mac Roman: only a to z change)
static std::string map_title(const versus_map &m)
{
	std::string s = m.name;
	for (char &c : s) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
	return s;
}

// an option on one line, name and value in one size: the name from x 48 (as far in as
// Survival's: a TV hides the edges), the value up to 288, smaller only if they'd meet;
// the picked one with an arrow before it
static void option_line(const char *name, const char *value, int y, bool on)
{
	if (on) text(">", 39, y, 1, true, 9);
	text(name, 48, y, 1, on, 9);
	const int w = font(9) ? text_width(name, font(9), 0) : 0;
	if (!value) return;
	const int room = 288 - 48 - 8 - w;
	int size = 9;
	while (size > 8 && font(size) && text_width(value, font(size), 0) > room) size--;
	text(value, 288, y, -1, on, size);
}

// a map's preview (RGBA5551, big-endian, pw x ph) averaged down to dw x dh, for the map
// screen; rows `pitch` pixels apart
static void small_preview(const uint8 *src, int pw, int ph, uint16 *dst, int dw, int dh, int pitch, int from = 0, int to = 1 << 30)	// (rows from.. to only)
{
	for (int y = from; y < dh && y < to; y++) {
		uint16 *d = dst + (size_t) y * pitch;
		const int y0 = y * ph / dh, y1 = std::max(y0 + 1, (y + 1) * ph / dh);
		for (int x = 0; x < dw; x++) {
			const int x0 = x * pw / dw, x1 = std::max(x0 + 1, (x + 1) * pw / dw);
			int R = 0, G = 0, B = 0, n = 0;
			for (int yy = y0; yy < y1; yy++)
				for (int xx = x0; xx < x1; xx++, n++) {
					const uint16 v = be16(src + ((size_t) yy * pw + xx) * 2);
					R += v >> 11; G += (v >> 6) & 31; B += (v >> 1) & 31;
				}
			d[x] = (uint16) (((R + n / 2) / n) << 11 | ((G + n / 2) / n) << 6 | ((B + n / 2) / n) << 1 | 1);
		}
	}
}
// the map screen's pictures (in 320x240 pixels): a picture, one to the next; its sheet of them
enum { COLS = 4, ROWS_SEEN = 4, CW = 58, CH = 33, PX = 66, PY = 39, SHEET_W = 256, SHEET_H = ROWS_SEEN * PY };
// the map screen's pictures read ahead (g_mc). The reserve: heap left free for the
// rest, as after a game it's in pieces and the big ones are wanted
// (left free. Less with the finished background kept, 600 KB that a level's loading gets back: else 4 of the 15 maps' pictures fitted)
#define CACHE_RESERVE ((sdl_n64_spin_kept() ? 480 : 700) * 1024)
static void map_cache_start(bool spin)
{
	map_cache_free();
	if (n64_low_ram) return;
	g_mc.on = true; g_mc.k = !spin ? 0 : g_spin_art == 2 ? 2 : 1;
	g_mc.small.assign(g_maps.size(), nullptr);
}
static uint16 *map_cache_alloc(size_t bytes)
{
	if (g_mc.full) return nullptr;
	// (asked first, the biggest piece too: a failing memalign unloads sounds to make room)
	const bool room = sdl_n64_heap_free_kb() >= (int) ((bytes + CACHE_RESERVE) / 1024) && sdl_n64_largest_free_kb() >= (int) (bytes / 1024) + 5;
	uint16 *p = room ? (uint16 *) memalign(16, bytes) : nullptr;
	if (!p) g_mc.full = true;
	return p;
}
static bool cart_read(const char *file, size_t off, void *p, size_t n)
{
	SDL_RWops *f = SDL_RWFromFile(file, "rb");
	if (!f) return false;
	const bool ok = SDL_RWseek(f, (Sint64) off, RW_SEEK_SET) >= 0 && SDL_RWread(f, p, 1, n) == n;
	SDL_RWclose(f);
	return ok;
}
static void map_cache_small(int idx)
{
	const int dw = CW * g_mc.k, dh = CH * g_mc.k;
	if (!g_mc.part) {
		uint16 *img = map_cache_alloc((size_t) dw * dh * 2);
		if (!img) return;
		g_mc.part = img; g_mc.part_of = idx; g_mc.part_rows = 0;
		g_mc.src.clear(); g_mc.src.reserve((size_t) g_maps[idx].pw * g_maps[idx].ph * 2);
		return;
	}
	const versus_map &m = g_maps[g_mc.part_of];
	const size_t whole = (size_t) m.pw * m.ph * 2, at = g_mc.src.size();
	if (at < whole) {	// read, 8 KB a frame (all at once, it dropped one); then scaled
		g_mc.src.resize(std::min(whole, at + 8192));
		if (!cart_read("rom:/Menu.n64", m.preview_off + at, g_mc.src.data() + at, g_mc.src.size() - at)) { free(g_mc.part); g_mc.part = nullptr; g_mc.full = true; }
		return;
	}
	small_preview(g_mc.src.data(), m.pw, m.ph, g_mc.part, dw, dh, dw, g_mc.part_rows, g_mc.part_rows + 8);
	if ((g_mc.part_rows += 8) < dh) return;
	g_mc.small[g_mc.part_of] = g_mc.part; g_mc.part = nullptr;
}
// a frame with nothing else to do: a little more read ahead: from
// the map shown (maps[shown]) outwards, then the other game types' maps
static void map_cache_tick(const std::vector<int> &maps, int shown)
{
	if (!g_mc.on) return;
	if (g_mc.k && !g_mc.sheet && !g_mc.sheet_tried) {
		g_mc.sheet_tried = true;
		g_mc.sheet = map_cache_alloc((size_t) SHEET_W * g_mc.k * SHEET_H * g_mc.k * 2);
		return;
	}
	if (g_mc.part) { map_cache_small(g_mc.part_of); return; }
	if (g_mc.full || !g_mc.k) return;
	const int n = (int) maps.size(), at = shown < n ? shown : 0;	// (RANDOM: from the first)
	for (int i = 0; i < n + (int) g_maps.size(); i++) {
		const int idx = i < n ? maps[(at + (i & 1 ? (i + 1) / 2 : -(i / 2)) + n) % n] : i - n;
		const versus_map &m = g_maps[idx];
		if (g_mc.small[idx] || !m.pw || !m.ph || !m.preview_off) continue;
		map_cache_small(idx);
		return;
	}
}
// 8 MB: the main menu, up and left alone for a moment, gets Versus ready, a little
// a frame: its fonts, its logo, the map screen's pictures. Kept until a game's
// about to load (n64_menu_free) or the credits come up; whatever isn't ready
// when Versus is opened is done then
static void versus_preload(int highlight)
{
	static int last = -2;
	static uint32 since;
	const uint32 now = SDL_GetTicks();
	if (highlight != last) { last = highlight; since = now; }
	if (n64_low_ram || !g_spin_pix || g_maps.empty() || now - since < 400) return;	// (not while the menu's being moved through)
	const int k = g_spin_art == 2 ? 2 : 1;
	for (int size : { 9, 11, 14 })
		if (k == 2 && g_fine_font[size * 2].empty() && fine_font(size * 2)) return;
	if (!g_fonts_ready[9]) { font(9); return; }	// (the words' widths are measured in it)
	if (LOBBY_LOGO != 0 && !g_lobby_logo.px && (sdl_n64_heap_free_kb() < CACHE_RESERVE / 1024 + 200 || sdl_n64_largest_free_kb() < 200)) return;	// (short of memory: nothing ahead)
	if (!lobby_logo_draw(k, 48)) return;	// (20 KB a frame)
	if (!g_mc.on) map_cache_start(true);
	map_cache_tick({}, 0);
}
/* The lobby's maps, all of them: A on its MAP row. Their pictures four to a
 * row, as one picture over the turning background (at 640x480 made for that,
 * if there's memory), RANDOM after them to the end of the row, the picked one framed and named; more
 * than four rows scroll. Any player in moves it, A takes the map, B leaves it
 * as it was. Returns the choice (as `map` in the lobby), or -1 */
static int map_screen(const std::vector<int> &maps, int choices, int sel, const bool *joined)
{
	if (choices > (int) maps.size()) choices = (choices + COLS - 1) / COLS * COLS;	// (RANDOM in every place left in its row: the user's wish)
	enum { ROWS = ROWS_SEEN, X0 = 32, Y0 = 34 };	// (in 320x240 pixels: the first picture)
	const int total = (choices + COLS - 1) / COLS;	// (rows, seen or not)
	int k = g_spin_art == 2 ? 2 : 1;
	uint16 *sheet = g_mc.sheet;	// (8 MB: got before the pictures read ahead; else now)
	const int SW = SHEET_W, SH = SHEET_H;
	if (!sheet) {
		for (;; k = 1) {
			sheet = (uint16 *) memalign(16, (size_t) SW * k * SH * k * 2);
			if (sheet || k == 1) break;
		}
		if (!sheet) return -1;
		if (g_mc.on && k == g_mc.k) g_mc.sheet = sheet;	// (kept while the lobby's up)
	}
	const int row_px = SW * k * PY * k;	// (a row of pictures and the gap under it)
	// The sheet's filled a little a frame, the picked one's row first: all of it before
	// the first frame stopped the background for a fifth of a second (the user saw it)
	bool clear[ROWS] = { false };	// (this row of the sheet: old pictures gone)
	uint8 got[ROWS] = { 0 };	// (its pictures in place, a bit each)
	int part = -1, part_rows = 0; size_t part_read = 0;	// the picture being read, then averaged down from its 160x92
	std::vector<uint16> cell((size_t) CW * k * CH * k);
	SDL_RWops *pf = nullptr;
	int top = std::max(0, std::min(sel / COLS - 1, total - ROWS)), shown = top;	// (the first row seen; the one the sheet has first)
	auto put = [&](int i, const uint16 *from) {	// (from null: RANDOM, or no picture: dark grey)
		const int row = i / COLS - top, dw = CW * k, dh = CH * k;
		uint16 *out = sheet + (size_t) row * row_px + i % COLS * PX * k;
		for (int y = 0; y < dh; y++) {
			uint16 *d = out + (size_t) y * SW * k;
			if (from) memcpy(d, from + (size_t) y * dw, (size_t) dw * 2);
			else for (int x = 0; x < dw; x++) d[x] = 0x18C7;
			data_cache_hit_writeback(d, (unsigned long) dw * 2);
		}
		got[row] |= 1 << i % COLS;
	};
	auto load_step = [&]() {	// a small piece of it; false: all there
		for (int row = 0; row < ROWS; row++) if (!clear[row]) {
			uint16 *out = sheet + (size_t) row * row_px;
			memset(out, 0, (size_t) row_px * 2);	// (see-through)
			data_cache_hit_writeback(out, (unsigned long) row_px * 2);
			clear[row] = true;
			return true;
		}
		if (part >= 0 && (part / COLS < top || part / COLS >= top + ROWS)) part = -1;	// (scrolled away)
		if (part >= 0) {
			const versus_map &m = g_maps[maps[part]];
			if (part_read < g_preview.size()) {
				const size_t n = std::min<size_t>(8192, g_preview.size() - part_read);
				if (SDL_RWseek(pf, (Sint64) (m.preview_off + part_read), RW_SEEK_SET) < 0 || SDL_RWread(pf, g_preview.data() + part_read, 1, n) != n) { put(part, nullptr); part = -1; }
				part_read += n;
				return true;
			}
			small_preview(g_preview.data(), m.pw, m.ph, cell.data(), CW * k, CH * k, CW * k, part_rows, part_rows + 6);
			if ((part_rows += 6) >= CH * k) {
				put(part, cell.data());
				const int idx = maps[part];
				if (g_mc.on && g_mc.k == k && !g_mc.small[idx] && !(g_mc.part && g_mc.part_of == idx))	// (8 MB: kept, as if read ahead)
					if (uint16 *keep = map_cache_alloc(cell.size() * 2)) { memcpy(keep, cell.data(), cell.size() * 2); g_mc.small[idx] = keep; }
				part = -1;
			}
			return true;
		}
		for (int q = -1; q < ROWS; q++) {
			const int row = q < 0 ? sel / COLS - top : q;
			for (int c = 0; c < COLS; c++) {
				const int i = (top + row) * COLS + c;
				if (i >= choices || (got[row] >> c & 1)) continue;
				const versus_map *m = i < (int) maps.size() ? &g_maps[maps[i]] : nullptr;
				const uint16 *kept = m && g_mc.on && g_mc.k == k ? g_mc.small[maps[i]] : nullptr;	// (read ahead)
				if (!kept && m && m->pw && m->ph) {
					if (!pf) pf = SDL_RWFromFile("rom:/Menu.n64", "rb");
					if (pf && preview_room((size_t) m->pw * m->ph * 2)) { part = i; part_read = 0; part_rows = 0; return true; }
				}
				put(i, kept);
				return true;
			}
		}
		return false;
	};
	std::vector<sdl_n64_text_layer> layers;
	std::vector<rec_mask> masks;
	uint32_t prev[4] = { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff };	// (nothing counts until released)
	int prev_dir[4] = { -1, -1, -1, -1 }; uint32_t since[4] = { 0 }, last[4] = { 0 };
	bool dirty = true, done = false, loading = true;
	uint32_t moved = 0;	// (when the choice last did)
	int said = 0;	// (the words too: one more each frame as it opens)
	int result = -1;
	while (!done) {
		const uint32_t now = SDL_GetTicks();
		sdl_n64_poll_pads();
		bool quiet = true;	// (no button changed: time to read ahead)
		for (int p = 0; p < 4 && !done; p++) {
			uint32_t b = 0; int sx = 0, sy = 0;
			if (!joined[p] || !sdl_n64_pad_state(p, &b, &sx, &sy)) continue;
			const uint32_t hit = b & ~prev[p];
			if (b != prev[p] && prev[p] != 0xffffffff) quiet = false;
			prev[p] = b;
			int dir = 0;
			if ((b & PAD_DU) || sy > 40) dir = 1;
			else if ((b & PAD_DD) || sy < -40) dir = 2;
			else if ((b & PAD_DL) || sx < -40) dir = 3;
			else if ((b & PAD_DR) || sx > 40) dir = 4;
			bool step = false;
			if (prev_dir[p] < 0) { if (!dir) prev_dir[p] = 0; }	// (held since before this screen: nothing until let go)
			else if (dir != prev_dir[p]) { prev_dir[p] = dir; since[p] = last[p] = now; step = dir != 0; }
			else if (dir && now - since[p] > 350 && now - last[p] > 110) { last[p] = now; step = true; }
			if (step) {
				if (dir == 3) sel = (sel + choices - 1) % choices;
				else if (dir == 4) sel = (sel + 1) % choices;
				else {	// up and down go round too; a last row with nothing in this column: its last map
					const int r = (sel / COLS + (dir == 1 ? total - 1 : 1)) % total;
					sel = std::min(r * COLS + sel % COLS, choices - 1);
				}
				dirty = true;
				moved = now;
				n64_menu_sound(_snd_computer_interface_page);
			}
			if (hit & PAD_A) { result = sel; done = true; n64_menu_sound(_snd_computer_interface_page); }
			else if (hit & PAD_B) { done = true; n64_menu_sound(_snd_computer_interface_logout); }
		}
		const bool drew = dirty;
		if (dirty) {
			dirty = false;
			quiet = false;
			if (sel / COLS < top) top = sel / COLS;
			if (sel / COLS >= top + ROWS) top = sel / COLS - ROWS + 1;
			if (top != shown) {	// scrolled: the rows still seen moved, the others to be read
				rspq_wait();	// (the last frame may still be drawing from it)
				const int by = top - shown;
				bool was_clear[ROWS]; uint8 was_got[ROWS];
				memcpy(was_clear, clear, sizeof clear); memcpy(was_got, got, sizeof got);
				if (by > 0 && by < ROWS) memmove(sheet, sheet + (size_t) by * row_px, (size_t) (ROWS - by) * row_px * 2);
				else if (by < 0 && -by < ROWS) memmove(sheet + (size_t) -by * row_px, sheet, (size_t) (ROWS + by) * row_px * 2);
				for (int row = 0; row < ROWS; row++) {
					const int from = row + by;
					clear[row] = from >= 0 && from < ROWS && was_clear[from];
					got[row] = clear[row] ? was_got[from] : 0;
					if (!clear[row]) { memset(sheet + (size_t) row * row_px, 0, (size_t) row_px * 2); clear[row] = true; }
				}
				data_cache_hit_writeback(sheet, (unsigned long) ROWS * row_px * 2);
				shown = top;
				loading = true;
			}
			rec_begin(&layers, &masks);
			lobby_logo_layer();	// (behind the pictures)
			{	// the pause menu's green outline round them (the user's idea). Not its see-through inside: that would lie over the pictures
				static const uint8 lime[3] = { 0, 255, 0 };
				enum { BX = X0 - 8, BY = Y0 - 6, BW = COLS * PX + 8, BH = ROWS * PY + 6, CUT = 10 };
				uint8 *solid = rec_have(lime, "the sides"), *slant = rec_have(lime, "the corner");
				if (!solid && (solid = rec_alloc(BH * 8))) { memset(solid, 255, BH * 8); data_cache_hit_writeback(solid, BH * 8); masks.push_back({ solid, lime, "the sides" }); }
				if (!slant && (slant = rec_alloc(CUT * 16))) {
					memset(slant, 0, CUT * 16);
					for (int j = 0; j < CUT; j++) { uint8 *r = slant + j * 16 + j; r[1] = 255; r[2] = 92; if (j) r[0] = 92; }	// (smoothed, as there)
					data_cache_hit_writeback(slant, CUT * 16);
					masks.push_back({ slant, lime, "the corner" });
				}
				if (solid && slant) {
					layers.push_back({ solid, BX, BY, BW - CUT, 1, (BW + 7) & ~7, 0x00FF00u });
					layers.push_back({ solid, BX, BY + BH - 1, BW, 1, (BW + 7) & ~7, 0x00FF00u });
					layers.push_back({ solid, BX, BY, 1, BH, 8, 0x00FF00u });
					layers.push_back({ solid, BX + BW - 1, BY + CUT, 1, BH - CUT, 8, 0x00FF00u });
					layers.push_back({ slant, BX + BW - CUT - 2, BY, CUT + 2, CUT, 16, 0x00FF00u });
				}
			}
			if (said < 5) { said++; dirty = true; }
			text("CHOOSE A MAP", 160, 22, 0, true, 14);
			// the frame round the picked one, two pixels thick
			const int f = g_spin_art == 2 ? 2 : 1, fw = (CW + 4) * f, fh = (CH + 4) * f, st = (fw + 7) & ~7, t = 2 * f;
			const int fx = X0 + sel % COLS * PX - 2, fy = Y0 + (sel / COLS - top) * PY - 2;
			uint8 *m = rec_have(k_gold, "the frame");
			if (!m && (m = rec_alloc((size_t) st * fh))) {
				memset(m, 0, (size_t) st * fh);
				for (int y = 0; y < fh; y++)
					for (int x = 0; x < fw; x++) if (x < t || x >= fw - t || y < t || y >= fh - t) m[y * st + x] = 255;
				data_cache_hit_writeback(m, (unsigned long) st * fh);
				masks.push_back({ m, k_gold, "the frame" });
			}
			if (m) layers.push_back({ m, fx * f, fy * f, fw, fh, st, (uint32_t) ((k_gold[0] << 16) | (k_gold[1] << 8) | k_gold[2]), f == 2 });
			if (said > 4) for (int q = (int) maps.size(); q < choices; q++) if (q / COLS >= top && q / COLS < top + ROWS)	// RANDOM's places, if it's one of the choices
				rec_question(X0 + q % COLS * PX + CW / 2, Y0 + (q / COLS - top) * PY + CH / 2, 48);
			const std::string title = sel < (int) maps.size() ? map_title(g_maps[maps[sel]]) : "RANDOM";
			const char *name = title.c_str();
			int size = 11;
			while (size > 8 && font(size) && text_width(name, font(size), 0) > 256) size--;
			if (said > 1) text(name, 160, 203, 0, true, size);
			if (said > 2) text("A: CHOOSE    B: BACK", 160, 217, 0, false, 9);
			if (said > 3 && total > ROWS) {	// (there's more than is seen)
				char v[24]; snprintf(v, sizeof v, "%d/%d", sel + 1, choices);
				text(v, 288, 217, -1, false, 9);
			}
			rec_end();
		}
		spin_present_still(layers, clear[ROWS - 1] ? sheet : nullptr, X0, Y0, SW * k, SH * k, SW * k * 2, 0, 1.f / k);
		global_idle_proc();
		if (loading && !done) {	// (3 ms of it a frame; one piece while the choice is moving, none as it moves)
			const uint32_t t0 = TICKS_READ();
			if (!drew || said < 5) while ((loading = load_step()) && now - moved > 250 && TICKS_SINCE(t0) < TICKS_FROM_MS(3)) {}
		}
		else if (quiet && !done) map_cache_tick(maps, sel);
	}
	rspq_wait();
	if (pf) SDL_RWclose(pf);
	free_masks(masks);
	if (sheet != g_mc.sheet) free(sheet);
	return std::min(result, (int) maps.size());	// (any RANDOM is the lobby's one)
}
/* A lobby setting's choices, one to a line: A on its row. Any player in moves,
 * A takes one (returned), B leaves it as it was (-1). Over the turning
 * background, or (spin false) on the lobby's still one; idle: called on frames
 * with nothing else to do */
template <typename I> static int list_screen(const char *title, const char *const *names, int n, int sel, const bool *joined, bool spin, I idle)
{
	std::vector<sdl_n64_text_layer> layers;
	std::vector<rec_mask> masks;
	uint32_t prev[4] = { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff };	// (nothing counts until released)
	int prev_dir[4] = { -1, -1, -1, -1 }; uint32_t since[4] = { 0 }, last[4] = { 0 };
	bool dirty = true, done = false;
	int result = -1;
	while (!done) {
		const uint32_t now = SDL_GetTicks();
		sdl_n64_poll_pads();
		bool quiet = true;
		for (int p = 0; p < 4 && !done; p++) {
			uint32_t b = 0; int sx = 0, sy = 0;
			if (!joined[p] || !sdl_n64_pad_state(p, &b, &sx, &sy)) continue;
			const uint32_t hit = b & ~prev[p];
			if (b != prev[p] && prev[p] != 0xffffffff) quiet = false;
			prev[p] = b;
			int dir = 0;
			if ((b & PAD_DU) || sy > 40) dir = 1;
			else if ((b & PAD_DD) || sy < -40) dir = 2;
			bool step = false;
			if (prev_dir[p] < 0) { if (!dir) prev_dir[p] = 0; }	// (held since before this screen: nothing until let go)
			else if (dir != prev_dir[p]) { prev_dir[p] = dir; since[p] = last[p] = now; step = dir != 0; }
			else if (dir && now - since[p] > 350 && now - last[p] > 110) { last[p] = now; step = true; }
			if (step) {
				sel = (sel + (dir == 1 ? n - 1 : 1)) % n;
				dirty = true;
				n64_menu_sound(_snd_computer_interface_page);
			}
			if (hit & PAD_A) { result = sel; done = true; n64_menu_sound(_snd_computer_interface_page); }
			else if (hit & PAD_B) { done = true; n64_menu_sound(_snd_computer_interface_logout); }
		}
		if (dirty) {
			dirty = false;
			quiet = false;
			if (spin) { rec_begin(&layers, &masks); lobby_logo_layer(); }
			else
			for (int y = 0; y < 240; y++)
				memcpy((uint8 *) g_comp->pixels + y * g_comp->pitch, (const uint8 *) g_base->pixels + y * g_base->pitch, 320 * 2);
			text(title, 160, 22, 0, true, 14);
			for (int i = 0; i < n; i++) {
				const int y = 56 + i * 18;
				if (i == sel) text(">", 39, y, 1, true, 11);
				text(names[i], 48, y, 1, i == sel, 11);
			}
			text("A: CHOOSE    B: BACK", 160, 217, 0, false, 9);
			if (spin) rec_end();
		}
		if (spin) spin_present_still(layers, nullptr, 0, 0, 0, 0, 0, 0);
		else sdl_n64_present_layers((const uint16_t *) g_comp->pixels, g_comp->pitch, NULL, 0, 0);
		global_idle_proc();
		if (quiet && !done) idle();
	}
	free_masks(masks);
	return result;
}
// The main menu left alone: a match between computer players, on a map picked at
// random, seen by one of them or by two on a split screen (the user's idea)
bool n64_demo_setup(n64_versus_setup *vs)
{
	std::vector<int> maps;
	for (int i = 0; i < (int) g_maps.size(); i++) if (g_maps[i].flags & k_game_types[0].entry_flag) maps.push_back(i);
	if (maps.empty()) return false;
	const uint32_t k = (SDL_GetTicks() * 2654435761u) >> 8;
	static int last = -1, views;	// (not the same map twice running, and one view and two in turn: the first by chance)
	int pick = (int) (k % maps.size());
	if (maps.size() > 1 && maps[pick] == last) pick = (pick + 1) % (int) maps.size();
	last = maps[pick];
	views = views ? 3 - views : 1 + (k >> 13 & 1);
	memset(vs, 0, sizeof *vs);
	vs->demo = 1;
	vs->humans = views;
	vs->players = n64_low_ram ? 4 : 6;
	vs->bot_skill = N64_BOT_NORMAL;
	for (int i = 0; i < 8; i++) { vs->ports[i] = i < views ? i : 4 + i - views; vs->colours[i] = i; }	// (a view goes with a controller: its own notes and settings)
	vs->game_type = k_game_types[0].type;
	vs->level = g_maps[last].level;
	vs->motion_sensor = 1;
	return true;
}
bool n64_lobby_survival;	// interface.cpp: the main menu's Survival (Survival's maps only; else Versus' games)
bool n64_versus_lobby(n64_versus_setup *vs)
{
	if (!load() || g_maps.empty()) return false;
	if (n64_lobby_survival) {	// Survival: no lobby, straight into one of its maps, picked at random
		const int t = COUNT(k_game_types) - 1;	// (Survival: the last game type)
		std::vector<int> maps;
		for (int i = 0; i < (int) g_maps.size(); i++) if (g_maps[i].flags & k_game_types[t].entry_flag) maps.push_back(i);
		if (maps.empty()) { n64_menu_sound(_snd_cant_toggle_switch); return false; }
		static uint32_t last = 0xFFFFFFFF;	// (not the same map twice running, if there's another)
		uint32_t k = (SDL_GetTicks() * 2654435761u) >> 8;
		int pick = (int) (k % maps.size());
		if (N64_SURVIVAL_SPEED_TEST)	// (the speed test's map: level 0, Sonic Electronic Ball Breakers)
			for (int i = 0; i < (int) maps.size(); i++) if (g_maps[maps[i]].level == 0) { pick = i; last = 0xFFFFFFFF; break; }
		if (maps.size() > 1 && (uint32_t) maps[pick] == last) pick = (pick + 1 + (int) ((k >> 12) % (maps.size() - 1))) % (int) maps.size();
		last = (uint32_t) maps[pick];
		n64_menu_sound(_snd_computer_interface_logon);
		vs->players = vs->humans = 1;
		vs->teams = 0;
		for (int i = 0; i < 4; i++) vs->ports[i] = vs->colours[i] = i;
		vs->game_type = k_game_types[t].type;
		vs->survival = 1;
		vs->level = g_maps[maps[pick]].level;
		vs->time_minutes = k_times[2];	// (as the lobby left them)
		vs->kill_limit = k_kills[0];
		vs->motion_sensor = 1;
		return true;
	}
	SDL_Surface *keep_comp = g_comp;
	if (!g_comp) g_comp = SDL_CreateRGBSurface(SDL_SWSURFACE, 320, 240, 16, 0xF800, 0x07C0, 0x003E, 0);
	if (!g_comp) return false;
	// the background, from the cartridge, into g_base (the menu's screens are
	// composed again afterwards)
	const bool spin = spin_load();	// the background turning on (its words then layers, the map's picture over it)
	if (!g_base && !spin) g_base = SDL_CreateRGBSurface(SDL_SWSURFACE, 320, 240, 16, 0xF800, 0x07C0, 0x003E, 0);
	if (!g_base && !spin) return false;
	g_base_kind = -2;
	for (int y = 0; !spin && y < 240 && y < g_bh; y++) {	// (turning: the still one isn't seen)
		static uint16 line[640];
		if (menu_row(g_bg_off, std::min(g_bw, 640), y, line))
			memcpy((uint8 *) g_base->pixels + y * g_base->pitch, line, (size_t) std::min(320, g_bw) * 2);
	}
	menu_rows_done();
	extern bool draw_clip_rect_active;
	draw_clip_rect_active = false;
	std::vector<sdl_n64_text_layer> spin_layers;
	std::vector<rec_mask> spin_masks;
	if (g_mc.on && spin && g_mc.k == (g_spin_art == 2 ? 2 : 1)) g_mc.full = false;	// (the main menu's begun it: goes on from there)
	else
	map_cache_start(spin);	// (8 MB: the maps' pictures read ahead from here on)
	// 4 MB: the map screen's 80 KB, while there's a piece that big: asked for each time, it often wasn't there and the screen didn't open
	if (n64_low_ram && spin) g_mc.sheet = (uint16 *) memalign(16, (size_t) SHEET_W * SHEET_H * 2);
	if (n64_low_ram && spin) preview_room(160 * 92 * 2);	// (and what its pictures are read into, while there's a piece that big)

	const int ntypes = COUNT(k_game_types) - 1;	// Versus' game types (Survival, last, has its own menu item)
	// (static: the settings stay as they were left, until the console is switched off. Survival never gets here)
	static int type = 0, map = 0, time_i = 2, kill_i = 0, sensor = 1, teams = 0, bots = 0, bot_skill = N64_BOT_NORMAL;
	static const char *const k_skills[] = { "EASY", "NORMAL", "HARD", "RAMPANT" };
	static int last_level = -1;	// the last match's map: RANDOM picks another
	int row = 0;
	bool joined[4] = { true, false, false, false };
	int order[4] = { 0, -1, -1, -1 }, nplayers = 1;	// the controllers in, lowest first (controller 2 is always PLAYER 2, whoever joined first)
	// back from a match: its players are still in (one unplugged since drops out
	// below). Only then: opened again from the main menu, it starts with controller 1 alone
	static int match_order[4], match_players;
	for (int i = 1; i < match_players; i++) { order[i] = match_order[i]; joined[order[i]] = true; nplayers = i + 1; }
	match_players = 0;
	// each controller's suit colour, kept until the console is switched off. Joining, a player gets
	// theirs back, or the first one free if somebody in has it (or never picked: slate, red, violet, yellow)
	static int colour[4] = { -1, -1, -1, -1 };
	auto taken = [&](int p, int c) { for (int q = 0; q < 4; q++) if (q != p && joined[q] && colour[q] == c) return true; return false; };
	// the order suits are given out in. Colourblind Mode: blue, yellow, white and orange first (slate and violet
	// look alike to many, red and green too); any can still be picked
	static const uint8 k_orders[2][SUITS] = { { 0, 1, 2, 3, 4, 5, 6, 7 }, { 6, 3, 4, 5, 0, 1, 2, 7 } };
	static int was_colourblind;
	if (was_colourblind != n64_colourblind) { was_colourblind = n64_colourblind; for (int &c : colour) c = -1; }	// (switched: given out again)
	const uint8 *order_of = k_orders[n64_colourblind ? 1 : 0];
	auto give_colour = [&](int p) { if (colour[p] < 0 || taken(p, colour[p])) { int k = 0; while (taken(p, order_of[k])) k++; colour[p] = order_of[k]; } };
	for (int i = 0; i < nplayers; i++) give_colour(order[i]);
	// and their side in a team game (0 red, 1 blue), kept too: the first time, the side with fewer players
	static const int k_side[2] = { N64_TEAM_RED, N64_TEAM_BLUE };
	static int side[4] = { -1, -1, -1, -1 };
	auto on_side = [&](int s) { int n = 0; for (int q = 0; q < 4; q++) n += joined[q] && side[q] == s; return n; };
	auto give_side = [&](int p) { if (side[p] < 0) side[p] = on_side(1) < on_side(0); };
	for (int i = 0; i < nplayers; i++) give_side(order[i]);
	// the computer players: on the first free lines, each in the first colour nobody has (or on the side
	// with fewer players). As many as asked for, if there's room for them beside the others
	enum { LINES = 8 };	// (a controller's each, then four more for computer players)
	int bot_colour[LINES], nbots = 0;	// (by line; -1: none there)
	auto place_bots = [&]() {
		int sides[2] = { on_side(0), on_side(1) };
		nbots = 0;
		for (int p = 0; p < LINES; p++) bot_colour[p] = -1;
		for (int p = 0; p < LINES; p++) {
			if ((p < 4 && joined[p]) || nbots >= bots || nplayers + nbots >= 8) continue;
			nbots++;
			if (teams) { const int s = sides[1] < sides[0]; sides[s]++; bot_colour[p] = k_side[s]; continue; }
			auto used = [&](int c) { for (int q = 0; q < LINES; q++) if ((q < 4 && joined[q] && colour[q] == c) || bot_colour[q] == c) return true; return false; };
			int k = 0;
			while (used(order_of[k])) k++;
			bot_colour[p] = order_of[k];
		}
		return teams && nplayers + nbots >= 2 && (!sides[0] || !sides[1]);	// (is a side empty)
	};
	auto side_empty = [&]() { return place_bots(); };
	uint32_t prev[4] = { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff };	// (nothing counts until released)
	int prev_dir[4] = { 0, 0, 0, 0 }; uint32_t dir_since[4] = { 0 }, dir_last[4] = { 0 };	// per controller: held directions repeat
	bool dirty = true, started = false, quit = false;
	auto maps_for = [&](int t) {
		std::vector<int> v;
		for (int i = 0; i < (int) g_maps.size(); i++) if (g_maps[i].flags & k_game_types[t].entry_flag) v.push_back(i);
		return v;
	};
	std::vector<int> maps = maps_for(type);
	// (after the last map: RANDOM, if there's more than one to pick from)
	auto choices = [&]() { return (int) maps.size() + (maps.size() > 1); };
	if (map >= choices()) map = 0;
	enum { ROW_TYPE, ROW_MAP, ROW_TIME, ROW_KILLS, ROW_SENSOR, ROW_TEAMS, ROW_BOTS, ROW_START, ROW_EXIT, ROWS };	// (monsters: always off)
	uint32_t b_held_since = 0;	// controller 1's B: held a second, it leaves the lobby
	bool b_stale = false;	// (...but not the one that closed a list or the maps, still held)
	auto set_type = [&](int t) {
		const bool random = !maps.empty() && map >= (int) maps.size();
		const std::string name = maps.empty() || random ? "" : g_maps[maps[map]].name;
		type = t;
		maps = maps_for(type);
		map = 0;	// (the same map, if it has this game type too)
		for (int i = 0; i < (int) maps.size(); i++) if (g_maps[maps[i]].name == name) map = i;
		if (random) map = choices() - 1;	// (RANDOM stays RANDOM)
		if (k_game_types[t].type >= N64_GAME_INFECTION) teams = 0;	// (its sides are its own)
	};

	while (!started && !quit) {
		const uint32_t now = SDL_GetTicks();
		sdl_n64_poll_pads();
		uint32_t b[4] = { 0, 0, 0, 0 }; int sx[4] = { 0 }, sy[4] = { 0 };
		bool connected[4];
		for (int p = 0; p < 4; p++) connected[p] = sdl_n64_pad_state(p, &b[p], &sx[p], &sy[p]) != 0;
		auto pressed = [&](int p, uint32_t m) { return (b[p] & m) && !(prev[p] & m); };
		// others join with Start or A, and leave with Start or B (or unplugging)
		bool just_joined[4] = { false, false, false, false };	// (the press that joins does nothing else)
		for (int p = 1; p < 4; p++) {
			if (!joined[p] && connected[p] && pressed(p, PAD_START | PAD_A) && nplayers < 4 && !n64_lobby_survival) {	// (Survival: one player)
				joined[p] = true; order[nplayers++] = p; dirty = true; just_joined[p] = true;
				std::sort(order, order + nplayers);
				give_colour(p); give_side(p);
				n64_menu_sound(_snd_teleport_out);
			} else if (joined[p] && (pressed(p, PAD_START | PAD_B) || !connected[p])) {
				n64_menu_sound(_snd_teleport_in);
				joined[p] = false;
				int k = 0;
				for (int i = 0; i < nplayers; i++) if (order[i] != p) order[k++] = order[i];
				nplayers = k; order[nplayers] = -1; dirty = true;
			}
		}
		bool picked = false;	// (a list or the map screen was opened)
		// any player in: up/down a row (held: repeats), A changes it (left/right don't:
		// the user's choice) and on START MATCH starts it (controller 1: Start too)
		for (int p = 0; p < 4; p++) {
		if (!joined[p] || !connected[p] || just_joined[p]) continue;
		int dir = 0;
		if ((b[p] & PAD_DU) || sy[p] > 40) dir = 1;
		else if ((b[p] & PAD_DD) || sy[p] < -40) dir = 2;
		bool step = false;
		if (prev_dir[p] < 0) { if (!dir) prev_dir[p] = 0; }	// (held since a list or the maps: nothing until let go)
		else if (dir != prev_dir[p]) { prev_dir[p] = dir; dir_since[p] = dir_last[p] = now; step = dir != 0; }
		else if (dir && now - dir_since[p] > 350 && now - dir_last[p] > 110) { dir_last[p] = now; step = true; }
		if (step) {
			dirty = true;
			n64_menu_sound(_snd_computer_interface_page);
			row = (row + (dir == 1 ? ROWS - 1 : 1)) % ROWS;
		}
		if (pressed(p, PAD_CU | PAD_CD | PAD_CL | PAD_CR)) {	// their suit colour: the next one nobody else has (or their side)
			const int d = pressed(p, PAD_CL | PAD_CD) ? SUITS - 1 : 1;	// (any C button, the user's wish: left and down back, right and up on)
			if (teams) side[p] = !side[p];
			else do colour[p] = (colour[p] + d) % SUITS; while (taken(p, colour[p]));
			dirty = true;
			n64_menu_sound(_snd_computer_interface_page);
		}
		if (pressed(p, PAD_L)) {	// how they move: the stick or the D-pad (the pause menu's, elsewhere: only controller 1 can pause here)
			n64_dpad_move ^= 1 << p;	// (not written to the save memory: the turning background stopped for that. Not kept, the user's choice; but a name keeps its own)
			dirty = true;
			n64_menu_sound(_snd_computer_interface_page);
		}
		if (pressed(p, PAD_R) && !n64_lobby_survival) {	// their name: the next one nobody here has, or none (made in Options)
			const uint8_t in[4] = { joined[0], joined[1], joined[2], joined[3] };
			n64_wear_next(p, in);
			dirty = true;
			n64_menu_sound(_snd_computer_interface_page);
		}
		if (!started && (pressed(p, PAD_A) || (p == 0 && pressed(0, PAD_START))) && row == ROW_START) {
			const bool surv = k_game_types[type].entry_flag == SURVIVAL_MAPS;	// (Survival: one player is enough)
			if (!side_empty() && nplayers + nbots >= (surv ? 1 : 2) && !maps.empty()) { started = true; n64_menu_sound(_snd_computer_interface_logon); }
			else n64_menu_sound(_snd_cant_toggle_switch);	// (not enough players yet, or all on one side)
		}
		if (!started && !quit && pressed(p, PAD_A) && row == ROW_MAP && spin && !maps.empty()) {	// all the maps, to pick from
			n64_menu_sound(_snd_computer_interface_page);
			const int pick = map_screen(maps, choices(), map, joined);
			if (pick >= 0) map = pick;
			picked = true;
			break;
		}
		if (!started && !quit && pressed(p, PAD_A) && row == ROW_MAP && !spin && !maps.empty()) {	// (no turning background, so no map screen: the next one)
			map = (map + 1) % choices();
			dirty = true;
			n64_menu_sound(_snd_computer_interface_page);
		}
		if (!started && !quit && pressed(p, PAD_A) && (row == ROW_TYPE || row == ROW_TIME || row == ROW_KILLS)) {	// its choices, to pick from
			n64_menu_sound(_snd_computer_interface_page);
			const char *names[8]; char values[8][16];
			const int n = row == ROW_TYPE ? ntypes : row == ROW_TIME ? COUNT(k_times) : COUNT(k_kills);
			for (int i = 0; i < n; i++) {
				if (row == ROW_TYPE) { names[i] = k_game_types[i].name; continue; }
				const int value = row == ROW_TIME ? k_times[i] : k_kills[i];
				if (!value) snprintf(values[i], sizeof values[i], "NONE");
				else snprintf(values[i], sizeof values[i], row == ROW_TIME ? "%d MINUTES" : "%d", value);
				names[i] = values[i];
			}
			const int pick = list_screen(row == ROW_TYPE ? "CHOOSE A GAME" : row == ROW_TIME ? "TIME LIMIT" : "KILL LIMIT", names, n,
				row == ROW_TYPE ? type : row == ROW_TIME ? time_i : kill_i, joined, spin, [&]() { map_cache_tick(maps, map); });
			if (pick >= 0) {
				if (row == ROW_TYPE) set_type(pick);
				else if (row == ROW_TIME) time_i = pick;
				else kill_i = pick;
			}
			picked = true;
			break;
		}
		if (!started && !quit && pressed(p, PAD_A) && row == ROW_BOTS) {	// how many, then how good
			static const char *const k_counts[] = { "NONE", "1", "2", "3", "4", "5", "6", "7" };
			n64_menu_sound(_snd_computer_interface_page);
			const int pick = list_screen("COMPUTER PLAYERS", k_counts, COUNT(k_counts), bots, joined, spin, [&]() { map_cache_tick(maps, map); });
			if (pick > 0) {
				const int s = list_screen("HOW GOOD ARE THEY?", k_skills, 4, bot_skill, joined, spin, [&]() { map_cache_tick(maps, map); });
				if (s >= 0) { bots = pick; bot_skill = s; }
			}
			else if (pick == 0) bots = 0;
			picked = true;
			break;
		}
		if (!started && !quit && pressed(p, PAD_A) && (row == ROW_SENSOR || row == ROW_TEAMS)) {	// (two choices: switched here)
			if (row == ROW_SENSOR) sensor = !sensor;
			else if (k_game_types[type].type < N64_GAME_INFECTION) teams = !teams;	// (its sides are its own)
			dirty = true;
			n64_menu_sound(_snd_computer_interface_page);
		}
		if (!started && !quit && pressed(p, PAD_A) && row == ROW_EXIT) { quit = true; n64_menu_sound(_snd_computer_interface_logout); }
		}
		if (picked) {	// back from a list or the maps: what's held doesn't count here until let go (nor the B that closed them)
			for (auto &q : prev) q = 0xffffffff;
			for (auto &q : prev_dir) q = -1;
			b_held_since = 0;
			b_stale = true;
			dirty = true;
			continue;
		}
		// controller 1's B leaves too, but only held (a second): a stray press doesn't
		if (!(b[0] & PAD_B)) b_stale = false;
		if ((b[0] & PAD_B) && !b_stale) {
			if (!b_held_since) b_held_since = now ? now : 1;
			else if (!quit && !started && now - b_held_since >= 1000) { quit = true; n64_menu_sound(_snd_computer_interface_logout); }
		} else b_held_since = 0;
		bool quiet = !dirty;	// (nothing to redraw, no button changed: time to read ahead)
		for (int p = 0; p < 4; p++) quiet = quiet && (b[p] == prev[p] || prev[p] == 0xffffffff);
		for (int p = 0; p < 4; p++) prev[p] = b[p];

		if (dirty) {	// draw the lobby
			dirty = false;
			uint16 *px = (uint16 *) g_comp->pixels;
			const int pitch = g_comp->pitch;
			if (spin) {	// (on the turning background: its words as layers, over the faint logo)
				rec_begin(&spin_layers, &spin_masks);
				lobby_logo_layer();
			}
			else
			for (int y = 0; y < 240; y++)
				memcpy((uint8 *) px + y * pitch, (const uint8 *) g_base->pixels + y * g_base->pitch, 320 * 2);
			if (side_empty()) text("BOTH TEAMS NEED A PLAYER", 160, 22, 0, true, 11);	// (it won't start)
			else text("VERSUS", 160, 22, 0, true, 14);
			char v[64];
			auto line = [&](int r, const char *name, const char *value, int y) { option_line(name, value, y, row == r); };
			line(ROW_TYPE, "GAME", k_game_types[type].name, 43);
			line(ROW_MAP, "MAP", maps.empty() ? "NO MAPS FOR THIS GAME" : map >= (int) maps.size() ? "RANDOM" : map_title(g_maps[maps[map]]).c_str(), 55);
			if (k_times[time_i]) snprintf(v, sizeof v, "%d MINUTES", k_times[time_i]); else snprintf(v, sizeof v, "NONE");
			line(ROW_TIME, "TIME LIMIT", v, 67);
			if (k_kills[kill_i]) snprintf(v, sizeof v, "%d", k_kills[kill_i]); else snprintf(v, sizeof v, "NONE");
			line(ROW_KILLS, "KILL LIMIT", v, 79);
			line(ROW_SENSOR, "MOTION SENSOR", sensor ? "ON" : "OFF", 91);
			line(ROW_TEAMS, "TEAMS", teams ? "ON" : "OFF", 103);
			if (bots) snprintf(v, sizeof v, "%d, %s", bots, k_skills[bot_skill]); else snprintf(v, sizeof v, "NONE");
			line(ROW_BOTS, "COMPUTER PLAYERS", v, 115);
			line(ROW_START, "START MATCH", nullptr, 134);
			line(ROW_EXIT, "EXIT", nullptr, 148);
			// the players
			const bool wide = bot_colour[4] >= 0;	// more than four: two columns, a name and how it plays each (its side is its colour)
			for (int i = 0; wide && i < LINES; i++) {
				const int y = 168 + i % 4 * 12, x = i < 4 ? 40 : 172;
				const bool cpu = bot_colour[i] >= 0, in = cpu || (i < 4 && joined[i]);
				if (!in && i >= 4) continue;
				int number = 1;
				for (int q = 0; q < i; q++) number += bot_colour[q] >= 0;
				if (cpu) snprintf(v, sizeof v, "CPU %d", number);
				else if (in) n64_player_label(i, v, sizeof v, "PLAYER %d");
				else snprintf(v, sizeof v, "PLAYER %d", i + 1);
				if (in) g_text_rgb = k_suit[cpu ? bot_colour[i] : teams ? k_side[side[i]] : colour[i]];
				text(v, x, y, 1, in, 9);
				g_text_rgb = nullptr;
				text(cpu ? k_skills[bot_skill] : !in ? "PRESS START" : n64_dpad_move >> i & 1 ? "D-PAD" : "ANALOG", x + 116, y, -1, in, 9);
			}
			for (int i = 0; i < (wide ? 0 : n64_lobby_survival ? 1 : 4); i++) {	// (Survival: one player)
				const int y = 168 + i * 12;
				const bool in = joined[i];	// (by controller: the rows of those not in stay between)
				// (three columns: the player and the movement in line with the options' names and values)
				if (in && !n64_lobby_survival) n64_player_label(i, v, sizeof v, "PLAYER %d");
				else snprintf(v, sizeof v, "PLAYER %d", i + 1);
				if (bot_colour[i] >= 0) {	// a computer player's line: one at a controller joins as before, and it moves on
					int number = 1;
					for (int q = 0; q < i; q++) number += bot_colour[q] >= 0;
					snprintf(v, sizeof v, "CPU %d", number);
					g_text_rgb = k_suit[bot_colour[i]];
					text(v, 48, y, 1, true, 9);
					g_text_rgb = nullptr;
					text(!teams ? "READY" : bot_colour[i] == N64_TEAM_BLUE ? "BLUE TEAM" : "RED TEAM", 168, y, 0, true, 9);
					text(k_skills[bot_skill], 288, y, -1, true, 9);
					continue;
				}
				if (in && !n64_lobby_survival) g_text_rgb = k_suit[teams ? k_side[side[i]] : colour[i]];	// in their suit's colour
				text(v, 48, y, 1, in, 9);
				g_text_rgb = nullptr;
				text(!in ? "PRESS START" : !teams ? "READY" : side[i] ? "BLUE TEAM" : "RED TEAM", 168, y, 0, in, 9);
				if (in) text(n64_dpad_move >> i & 1 ? "D-PAD" : "ANALOG", 288, y, -1, true, 9);	// (its movement: L)
			}
			text(n64_lobby_survival ? "C: COLOR   L: MOVEMENT" : teams ? "C: TEAM   L: MOVEMENT   R: NAME" : "C: COLOR   L: MOVEMENT   R: NAME", 168, 218, 0, false, 9);
			if (spin) rec_end();
		}
		if (spin) spin_present_still(spin_layers, nullptr, 0, 0, 0, 0, 0, 0);
		else sdl_n64_present_layers((const uint16_t *) g_comp->pixels, g_comp->pitch, NULL, 0, 0);	// (waits for the screen)
		global_idle_proc();	// (the music, and the sounds that have ended let go: each kept 2 KB, and on 4 MB the map screen soon had no room)
		if (quiet && !started && !quit) map_cache_tick(maps, map);
	}
	if (started) {	// fade to black, so the match starts from black
		for (int k = 1; k <= 8; k++) {
			if (spin) spin_present_still(spin_layers, nullptr, 0, 0, 0, 0, 0, k * 255 / 8);
			else
			sdl_n64_present_layers((const uint16_t *) g_comp->pixels, g_comp->pitch, NULL, 0, k * 255 / 8);
			Music::instance()->Idle();
		}
		// the main menu isn't what's on the screen any more: else its fade-out, which begin_game
		// still runs (for the music), showed the turning menu again and faded that out too
		g_last_kind = -1;
		place_bots();
		vs->humans = nplayers;
		vs->players = nplayers + nbots;
		vs->bot_skill = bot_skill;
		match_players = nplayers;	// (for when the match is over)
		for (int i = 0; i < 4; i++) match_order[i] = order[i];
		for (int i = 0; i < 8; i++) vs->ports[i] = i < nplayers ? order[i] : i;
		for (int i = 0; i < 8; i++) vs->colours[i] = i >= nplayers ? i : teams ? k_side[side[order[i]]] : colour[order[i]];
		for (int p = 0, i = nplayers; p < LINES; p++) if (bot_colour[p] >= 0) { vs->ports[i] = 4 + i - nplayers; vs->colours[i++] = bot_colour[p]; }
		vs->teams = teams;
		vs->game_type = k_game_types[type].type;
		vs->survival = k_game_types[type].entry_flag == SURVIVAL_MAPS;
		int pick = map;
		if (pick >= (int) maps.size()) {	// RANDOM: any but the last match's (the time it took to press START is chance enough)
			const uint32_t k = (SDL_GetTicks() * 2654435761u) >> 8;
			pick = (int) (k % maps.size());
			if (g_maps[maps[pick]].level == last_level) pick = (pick + 1 + (int) ((k >> 12) % (maps.size() - 1))) % (int) maps.size();
		}
		last_level = vs->level = g_maps[maps[pick]].level;
		vs->time_minutes = k_times[time_i];
		vs->kill_limit = k_kills[kill_i];
		vs->motion_sensor = sensor;
	}
	if (spin) rspq_wait();	// (the last frame: its words)
	free_masks(spin_masks);
	if (!g_lobby_logo.px) lobby_logo_free();	// (no room for it: tried again next time)
	if (n64_low_ram) std::vector<uint8>().swap(g_preview);
	if (started || n64_low_ram || !spin) { map_cache_free(); lobby_logo_free(); }	// (the match: as much memory as before. 8 MB, back to the main menu: kept for next time)
	g_base_kind = -2;	// (the main menu composes its own screen again)
	if (!keep_comp) { SDL_FreeSurface(g_comp); g_comp = NULL; }
	return started;
}

/* The main menu's Options (sdl2-n64's sdl_n64_preferences reads the pad and
 * keeps the settings; this draws it): on the menu's background, in Bank
 * Gothic, as the lobby. Returns false if the menu's pictures can't be had
 * (sdl2-n64 then draws its plain screen). */
static bool g_opt_comp_ours;
static int g_opt_drawn = -1;
static std::vector<sdl_n64_text_layer> g_opt_layers;	// (the turning background: its words, as layers)
static std::vector<rec_mask> g_opt_masks;
static void options_reset() { g_opt_drawn = -1; }
// a screen of words on the menu's background (Options, Cheats): words() writes
// them, again only when key (what they show) changes
template <typename W> static int words_screen(int key, W words, int black = 0)	// (black: fading out, 0-255)
{
	if (!load()) return 0;
	std::vector<sdl_n64_text_layer> &layers = g_opt_layers;
	std::vector<rec_mask> &masks = g_opt_masks;
	if (spin_load()) {	// on the turning background: the words as layers (made again when they change), a frame each call
		if (key != g_opt_drawn || layers.empty()) {
			extern bool draw_clip_rect_active;
			draw_clip_rect_active = false;
			rec_begin(&layers, &masks); words(); rec_end();
			g_opt_drawn = key;
		}
		spin_present_still(layers, nullptr, 0, 0, 0, 0, 0, black);
		return 1;
	}
	key |= 1 << 20;	// (drawn the other way)
	if (key == g_opt_drawn && !black) return 2;	// (still, nothing drawn: g_opt_drawn when it changes)
	if (!g_comp) { g_comp = SDL_CreateRGBSurface(SDL_SWSURFACE, 320, 240, 16, 0xF800, 0x07C0, 0x003E, 0); g_opt_comp_ours = g_comp != NULL; }
	if (!g_comp) return 0;
	if (!g_base) g_base = SDL_CreateRGBSurface(SDL_SWSURFACE, 320, 240, 16, 0xF800, 0x07C0, 0x003E, 0);
	if (!g_base) return 0;
	if (g_base_kind != -3) {	// the background, from the cartridge (the main menu composes its own again afterwards)
		g_base_kind = -3;
		for (int y = 0; y < 240 && y < g_bh; y++) {
			static uint16 line[640];
			if (menu_row(g_bg_off, std::min(g_bw, 640), y, line))
				memcpy((uint8 *) g_base->pixels + y * g_base->pitch, line, (size_t) std::min(320, g_bw) * 2);
		}
		menu_rows_done();
	}
	extern bool draw_clip_rect_active;
	draw_clip_rect_active = false;
	uint16 *px = (uint16 *) g_comp->pixels;
	const int pitch = g_comp->pitch;
	for (int y = 0; y < 240; y++)
		memcpy((uint8 *) px + y * pitch, (const uint8 *) g_base->pixels + y * g_base->pitch, 320 * 2);
	words();
	sdl_n64_present_layers((const uint16_t *) g_comp->pixels, g_comp->pitch, NULL, 0, black);
	g_opt_drawn = key;
	return 1;
}
extern "C" const char *const n64_erase_words[] = { "NO SAVED GAME", "PRESS A", "ERASE IT?  < NO >", "ERASE IT?  < YES >", "ERASED", "COULDN'T BE ERASED" };	// (sdl2-n64's ERASE_NOTHING...)
extern "C" int n64_options_draw(int row, int mono, int music, int effects, int sharp, int flashes, int colourblind, int erase)
{
	return words_screen(row | (mono << 3) | (sharp << 4) | (flashes << 5) | (colourblind << 6) | (erase << 7) | (music << 10) | (effects << 13), [&]() {
		lobby_logo_layer();
		text("OPTIONS", 160, 22, 0, true, 14);
		// (a line each, as the Versus lobby's)
		auto item = [&](int r, const char *name, const char *value, int y) { option_line(name, value, y, row == r); };
		item(0, "SOUND", mono ? "MONO" : "STEREO", 44);
		static const char *const k_volume[] = { "OFF", "25%", "50%", "75%", "100%" };
		item(1, "MUSIC VOLUME", k_volume[music], 58);
		item(2, "EFFECTS VOLUME", k_volume[effects], 72);
		item(3, "RENDERING", sharp ? "SHARP" : "SMOOTH", 86);
		item(4, "SCREEN FLASHES", flashes ? "ON" : "OFF", 100);	// (when hit or picking up)
		item(5, "COLOURBLIND MODE", colourblind ? "ON" : "OFF", 114);	// (the motion sensor's dots, and the suits Versus gives out)
		item(6, "CONTROLS", "PRESS A ON YOURS", 128);	// (each controller has its own)
		item(7, "CLEAR SAVE DATA", n64_erase_words[erase], 142);
#ifndef N64_RELEASE
		text("BETA RELEASE", 300, 222, -1, false, 9);	// (the user's wish: goes when it's no longer one)
#endif
	});
}
// ...and its CONTROLS: one controller's own
extern "C" int n64_controls_draw(int port, int row, int dpad, int invert)
{
	return words_screen(1 << 17 | row | (port << 1) | (dpad << 3) | (invert << 4), [&]() {
		lobby_logo_layer();
		char title[24]; snprintf(title, sizeof title, "PLAYER %d CONTROLS", port + 1);
		text(title, 160, 22, 0, true, 14);
		const char *const name = n64_worn_name(port);
		option_line("NAME", name ? name : "NONE", 44, row == 0);
		option_line("MOVEMENT", dpad ? "D-PAD" : "ANALOG", 58, row == 1);
		option_line("INVERT LOOK", invert ? "ON" : "OFF", 72, row == 2);
	});
}
/* ...and its NAME: the eight there are, with what each has done in Versus. Only that controller's
 * buttons count. Written to the save memory as Options' other settings are, as it closes */
static int g_names_key;
template <typename W> static bool names_words(bool dirty, W words)	// false: no menu background to draw on
{
	if (dirty) g_names_key = (g_names_key + 1) & 0xffff;
	const int drew = words_screen(1 << 18 | g_names_key, words);
	if (drew != 1) SDL_Delay(16);
	global_idle_proc();
	return drew != 0;
}
struct pad_steps {	// a controller's presses, and its steps up, down, left and right (held: again and again)
	uint32_t prev = 0xffffffff, since = 0, last = 0; int was = -1;
	uint32_t hit = 0; int dir = 0;
	void read(int port)
	{
		uint32_t b = 0; int sx = 0, sy = 0;
		sdl_n64_poll_pads();
		if (!sdl_n64_pad_state(port, &b, &sx, &sy)) { hit = PAD_B; dir = 0; return; }	// (unplugged: out)
		hit = b & ~prev; prev = b;
		const uint32_t now = SDL_GetTicks();
		const int d = (b & PAD_DU) || sy > 40 ? 1 : (b & PAD_DD) || sy < -40 ? 2 : (b & PAD_DL) || sx < -40 ? 3 : (b & PAD_DR) || sx > 40 ? 4 : 0;
		dir = 0;
		if (was < 0) { if (!d) was = 0; }	// (held since before: nothing until let go)
		else if (d != was) { was = d; since = last = now; dir = d; }
		else if (d && now - since > 350 && now - last > 90) { last = now; dir = d; }
	}
};
// a name written a letter at a time; false: left as it was
static bool name_entry(int port, char *name)
{
	static const char k_letters[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.";
	const int n = sizeof k_letters - 1;
	int letter[N64_NAME_LEN] = { 0 }, at = 0;
	for (int i = 0; i < N64_NAME_LEN && name[i]; i++) { const char *const c = strchr(k_letters, name[i]); letter[i] = c ? (int) (c - k_letters) : 0; at = std::min(i + 1, N64_NAME_LEN - 1); }
	if (!name[0]) letter[0] = 1;
	pad_steps pad;
	for (bool dirty = true;; dirty = false) {
		pad.read(port);
		if (pad.dir == 1 || pad.dir == 2) { letter[at] = (letter[at] + (pad.dir == 1 ? 1 : n - 1)) % n; dirty = true; }
		else if (pad.dir == 4 || (pad.hit & PAD_A)) { if (at < N64_NAME_LEN - 1) { at++; dirty = true; } }
		else if (pad.dir == 3) { if (at) { at--; dirty = true; } }
		if (dirty && (pad.dir || pad.hit)) n64_menu_sound(_snd_computer_interface_page);
		if (pad.hit & PAD_B) {	// the last letter gone; none left: out
			if (!at && !letter[0]) return false;
			if (letter[at]) letter[at] = 0; else { at--; letter[at] = 0; }
			if (!at && !letter[0]) return false;
			dirty = true;
			n64_menu_sound(_snd_computer_interface_page);
		}
		if (pad.hit & PAD_START) {
			char t[N64_NAME_LEN + 1]; int len = 0, first = 0;
			for (int i = 0; i < N64_NAME_LEN; i++) { t[i] = k_letters[letter[i]]; if (t[i] != ' ') len = i + 1; }
			t[len] = 0;
			while (t[first] == ' ') first++;
			if (t[first]) { strcpy(name, t + first); return true; }
			n64_menu_sound(_snd_cant_toggle_switch);	// (no letters at all)
		}
		if (!names_words(dirty, [&]() {
			lobby_logo_layer();
			box_layers(160 - 118, 72, 236, 96, 18);	// (the pause menu's: the user's wish)
			text("ENTER A NAME", 160, 92, 0, true, 11);
			for (int i = 0; i < N64_NAME_LEN; i++) {
				const char c[2] = { k_letters[letter[i]], 0 };
				const int x = 160 + (2 * i - N64_NAME_LEN + 1) * 12;
				if (c[0] != ' ') text(c, x, 122, 0, i == at, 14);
				text(i == at ? "^" : "-", x, 137, 0, i == at, 9);
			}
			text("A: NEXT   B: ERASE   START: DONE", 160, 157, 0, false, 9);
		})) return false;
	}
}
extern "C" void n64_names_screen(int port)
{
	enum { NONE_ROW = N64_NAMES, ROWS };
	int row = n64_worn[port] ? n64_worn[port] - 1 : NONE_ROW, sure = -1;	// (sure: whose Z has been pressed once)
	pad_steps pad;
	for (bool dirty = true;; dirty = false) {
		pad.read(port);
		if (pad.dir == 1 || pad.dir == 2) { row = (row + (pad.dir == 1 ? ROWS - 1 : 1)) % ROWS; sure = -1; dirty = true; n64_menu_sound(_snd_computer_interface_page); }
		const bool used = row < N64_NAMES && n64_names[row].name[0];
		if (pad.hit & PAD_B) {
			if (sure < 0) { n64_menu_sound(_snd_computer_interface_logout); return; }
			sure = -1; dirty = true;
		}
		else if ((pad.hit & PAD_A) && (row == NONE_ROW || used)) { n64_wear(port, row == NONE_ROW ? -1 : row); n64_menu_sound(_snd_switch_on); return; }
		else if (row < N64_NAMES && (pad.hit & (used ? PAD_R : PAD_A))) {	// a new one, worn at once; or its letters changed, its record kept
			n64_menu_sound(_snd_computer_interface_page);
			char t[N64_NAME_LEN + 1]; strcpy(t, n64_names[row].name);
			if (name_entry(port, t)) {
				bool twice = false;	// (two the same couldn't be told apart)
				for (int i = 0; i < N64_NAMES; i++) twice = twice || (i != row && !strcmp(n64_names[i].name, t));
				if (twice) n64_menu_sound(_snd_cant_toggle_switch);
				else { strcpy(n64_names[row].name, t); n64_names_changed = 1; if (!used) { n64_name_plays(port, row); n64_wear(port, row); } n64_menu_sound(_snd_switch_on); }
			}
			pad = pad_steps(); sure = -1; dirty = true;
		}
		else if ((pad.hit & PAD_Z) && used) {
			if (sure == row) { n64_name_clear(row); sure = -1; n64_menu_sound(_snd_switch_off); }
			else { sure = row; n64_menu_sound(_snd_computer_interface_page); }
			dirty = true;
		}
		if (!names_words(dirty, [&]() {
			lobby_logo_layer();
			char v[40]; snprintf(v, sizeof v, "PLAYER %d NAME", port + 1);
			text(v, 160, 22, 0, true, 14);
			text("WINS", 180, 44, -1, false, 9); text("KILLS", 234, 44, -1, false, 9); text("DEATHS", 288, 44, -1, false, 9);
			for (int i = 0; i < ROWS; i++) {
				const int y = 60 + i * 15;
				const bool on = i == row;
				if (on) text(">", 39, y, 1, true, 9);
				if (i == NONE_ROW) { text("NO NAME", 48, y, 1, on, 9); continue; }
				const n64_name &m = n64_names[i];
				if (!m.name[0]) { text("- NEW -", 48, y, 1, on, 9); continue; }
				text(m.name, 48, y, 1, on, 9);
				snprintf(v, sizeof v, "%d", m.wins); text(v, 180, y, -1, on, 9);
				snprintf(v, sizeof v, "%d", m.kills); text(v, 234, y, -1, on, 9);
				snprintf(v, sizeof v, "%d", m.deaths); text(v, 288, y, -1, on, 9);
			}
			const bool has = row < N64_NAMES && n64_names[row].name[0];
			if (sure >= 0) { snprintf(v, sizeof v, "ERASE %s?   Z: YES   B: NO", n64_names[sure].name); text(v, 160, 212, 0, true, 9); }
			else text(has ? "A: CHOOSE   R: RENAME   Z: ERASE" : row < N64_NAMES ? "A: NEW NAME   B: BACK" : "A: CHOOSE   B: BACK", 160, 212, 0, false, 9);
		})) return;
	}
}
// NEW GAME (sdl2-n64's sdl_n64_new_game_menu, as Options), a screen after another, 8 rows each: which one, once
// New Game + has been earned; alone or with others; who (joined: a bit per controller); how hard
extern "C" const char *const n64_difficulty_names[] = { "KINDERGARTEN", "EASY", "NORMAL", "MAJOR DAMAGE", "TOTAL CARNAGE" };	// (Marathon 2's own names)
extern "C" int n64_new_game_draw(int row, int joined, int black)
{
	const int drawn = words_screen((1 << 17) | (joined << 8) | row, [&]() {
		const int step = row / 8;
		lobby_logo_layer();
		text(step == 3 ? "DIFFICULTY" : step == 2 ? "MULTIPLAYER" : "NEW GAME", 160, 22, 0, true, 14);
		if (step == 3) {
			for (int i = 0; i < 5; i++) option_line(n64_difficulty_names[i], nullptr, 44 + 14 * i, row % 8 == i);
			return;
		}
		if (step == 2) {	// (as the Versus lobby's players: by controller, each in the suit colour n64_join_player will give them)
			for (int i = 0, colour = 0; i < 4; i++) {
				const bool in = joined >> i & 1;
				char v[32];
				if (in) n64_player_label(i, v, sizeof v, "PLAYER %d"); else snprintf(v, sizeof v, "PLAYER %d", i + 1);
				if (in) g_text_rgb = k_suit[colour++];
				text(v, 48, 44 + 14 * i, 1, in, 9);
				g_text_rgb = nullptr;
				text(in ? "READY" : "PRESS START", 288, 44 + 14 * i, -1, in, 9);
			}
			text(joined > 1 ? "A: CONTINUE   B: BACK" : "WAITING FOR PLAYERS   B: BACK", 160, 206, 0, false, 9);
			return;
		}
		if (step == 1) {
			option_line("SINGLE PLAYER", nullptr, 44, row % 8 == 0);
			option_line("MULTIPLAYER", nullptr, 58, row % 8 == 1);
			return;
		}
		option_line("NEW GAME+", nullptr, 44, row == 0);	// (first: the user's choice)
		option_line("DEFAULT", nullptr, 58, row == 1);
	}, black);
	// (faded out: the main menu isn't what's on the screen, and begin_game's own fade doesn't show it; as the Versus lobby)
	if (black >= 255) g_last_kind = -1;
	return drawn;
}
// The main menu's Cheats (sdl2-n64's sdl_n64_cheats_menu, as Options)
extern "C" const char *const n64_cheat_names[N64_CHEAT_COUNT] = { "MIRROR MODE", "LOW GRAVITY", "TURBO ENEMIES", "PERFECT MOTION SENSOR", "DUAL WIELDING",
	"ONE PUNCH", "ALL WEAPONS", "INVISIBILITY", "GOD MODE", "FAST PUNCH", "UNLIMITED AMMO" };
// behind its words, as the logo behind Options': the user's picture (src/images/Phor.png, in its
// own colour; tools/bake_menu.py), read when the screen's opened and freed when it's closed
enum { CHEAT_LOGO = 25, CHEAT_LOGO_Y = 144 };	// percent solid (red's darker than the logo's gold); its middle: low, clear of the title, its bottom tip off the screen (the user's choice)
static struct { uint8 *px; int w, h; uint32_t rgb; bool tried; } g_cheat_logo;
static void cheat_logo_layer()
{
	if (!g_rec) return;	// (the still background: none, as Options)
	auto &l = g_cheat_logo;
	const int k = g_spin_art == 2 ? 2 : 1;
	if (!l.tried) {
		l.tried = true;
		SDL_RWops *f = SDL_RWFromFile("rom:/CheatLogo.n64", "rb");
		uint8 b[16];
		if (f && SDL_RWread(f, b, 1, 16) == 16 && !memcmp(b, "N6CL", 4)) {
			const int large = be16(b + 8) * be16(b + 10);
			l.rgb = (uint32_t) b[4] << 16 | b[5] << 8 | b[6];
			l.w = be16(b + (k == 2 ? 8 : 12)); l.h = be16(b + (k == 2 ? 10 : 14));
			const size_t bytes = (size_t) l.w * l.h;	// (188 KB at 640x480, 47 KB on 4 MB; no room: none)
			if (sdl_n64_largest_free_kb() >= (int) (bytes / 1024) + 5) l.px = (uint8 *) memalign(16, bytes);
			if (l.px && ((k == 1 && SDL_RWseek(f, 16 + large, RW_SEEK_SET) < 0) || SDL_RWread(f, l.px, 1, bytes) != bytes)) { free(l.px); l.px = nullptr; }
			if (l.px) data_cache_hit_writeback(l.px, (unsigned long) bytes);
		}
		if (f) SDL_RWclose(f);
	}
	if (l.px) g_rec->push_back({ l.px, 160 * k - l.w / 2, CHEAT_LOGO_Y * k - l.h / 2, l.w, l.h, l.w, (uint32_t) (255 - 255 * CHEAT_LOGO / 100) << 24 | l.rgb, k == 2 });
}
static void cheat_logo_free()
{
	if (g_cheat_logo.px) rspq_wait();	// (as lobby_logo_free)
	free(g_cheat_logo.px);
	g_cheat_logo = {};
}
// open: the ones that can be turned on (the others are ???: neither what they are nor how they're unlocked is said, the user's choice)
extern "C" int n64_cheats_draw(int row, int cheats, int open)
{
	return words_screen((1 << 16) | (row << N64_CHEAT_COUNT) | cheats, [&]() {
		cheat_logo_layer();
		text("CHEATS", 160, 22, 0, true, 14);
		for (int i = 0; i < N64_CHEAT_COUNT; i++) {
			const int y = 46 + i * 13;	// (eleven, clear of the words under them)
			if (i == row) text(">", 39, y, 1, true, 11);
			const bool locked = !(open >> i & 1);
			g_text_rgb = locked ? k_grey : nullptr;
			text(locked ? "???" : n64_cheat_names[i], 48, y, 1, i == row, 11);
			if (!locked) text(cheats >> i & 1 ? "ON" : "OFF", 272, y, -1, i == row, 11);
			g_text_rgb = nullptr;
		}
		if (open >> row & 1) text(N64_CHEATS_VERSUS >> row & 1 ? "SINGLE PLAYER, CO-OP AND VERSUS" : "SINGLE PLAYER AND CO-OP ONLY", 160, 206, 0, false, 9);	// (the chosen one)
		else if (open) return;	// (a locked one: nothing's said about it)
		else {	// (the user's idea; that there are some to find, not where: how each is unlocked stays unsaid)
			text("NO CHEATS UNLOCKED YET", 160, 192, 0, true, 11);
			text("EXPLORE THE LEVELS TO FIND THEM", 160, 208, 0, false, 9);
		}
	});
}
// their sounds (as the lobby's): 0 another row, 1 a setting switched on/off, 2 off, 3 leaving, 4 a locked cheat
extern "C" void n64_options_sound(int what)
{
	static const short k[] = { _snd_computer_interface_page, _snd_switch_on, _snd_switch_off, _snd_computer_interface_page, _snd_cant_toggle_switch };	// (leaving: the menu's own click)
	if (what >= 0 && what < 5) n64_menu_sound(k[what]);
}
extern "C" void n64_options_done(void)
{
	options_reset();
	free_masks(g_opt_masks);	// (its words' masks: none kept once it's closed)
	g_opt_layers.clear();
	cheat_logo_free();
	if (n64_low_ram || !g_lobby_logo.px) lobby_logo_free();	// (8 MB: kept on the main menu)
	if (g_opt_comp_ours) { SDL_FreeSurface(g_comp); g_comp = NULL; g_opt_comp_ours = false; }
	g_base_kind = -2;	// (the main menu's own screen composed again)
}

// The same logo behind the results (sdl_n64_text_screen, on black, 320x240): a row at a time out of the cartridge, as a level's
// memory is still in use
extern "C" void n64_faint_logo_on(uint16_t *px, int stride, int w, int h)	// stride: in pixels
{
	SDL_RWops *f = SDL_RWFromFile("rom:/FaintLogo.n64", "rb");
	if (!f) return;
	uint8 b[16], cov[336];
	if (SDL_RWread(f, b, 1, 16) == 16 && !memcmp(b, "N6FL", 4)) {
		const int lw = be16(b + 8), lh = be16(b + 10), row = (lw + 7) & ~7, x0 = (w - lw) / 2, y0 = (h - lh) / 2;
		if (row <= (int) sizeof cov && x0 >= 0 && y0 >= 0 && SDL_RWseek(f, ((be16(b + 4) + 7) & ~7) * be16(b + 6), RW_SEEK_CUR) >= 0)
			for (int y = 0; y < lh && SDL_RWread(f, cov, 1, row) == (size_t) row; y++)
				for (int x = 0; x < lw; x++) if (cov[x]) {
					auto part = [&](int c) { return (k_logo[c] * cov[x] * LOBBY_LOGO / 25500 + 4) >> 3; };
					px[(y0 + y) * stride + x0 + x] = (uint16) (part(0) << 11 | part(1) << 6 | part(2) << 1 | 1);
				}
	}
	SDL_RWclose(f);
}
/* The end of a match: the players' scores, best first, on a plain screen (a
 * level's memory is still in use: no menu pictures), until a button. */
void n64_versus_results(void)
{
	struct row { int player; long ranking; short kills, deaths; };
	std::vector<row> rows;
	for (int i = 0; i < dynamic_world->player_count && i < 8; i++) {
		row r; r.player = i;
		r.ranking = get_player_net_ranking(i, &r.kills, &r.deaths, false);
		rows.push_back(r);
	}
	std::sort(rows.begin(), rows.end(), [](const row &a, const row &b) { return a.ranking > b.ranking; });
	if (!n64_demo && GET_GAME_TYPE() != _game_of_cooperative_play) {	// the records of those with a name: a win is first place alone, or the leading side
		short k, d;
		const long red = n64_team_game ? n64_team_ranking(N64_TEAM_RED, &k, &d) : 0, blue = n64_team_game ? n64_team_ranking(N64_TEAM_BLUE, &k, &d) : 0;
		bool any = false;
		for (auto &r : rows) {
			const int port = n64_player_port[r.player];
			if (port > 3 || !n64_worn_name(port)) continue;
			const bool won = n64_team_game ? red != blue && get_player_data(r.player)->team == (red > blue ? N64_TEAM_RED : N64_TEAM_BLUE)
				: rows.size() > 1 && r.player == rows[0].player && rows[0].ranking > rows[1].ranking;
			n64_name_match(port, won, r.kills, r.deaths);
			any = true;
		}
		if (any) n64_settings_keep();	// (4 MB, no memory for it: again when the game ends)
	}
	const bool many = rows.size() > 4;	// (closer together: no empty lines, a score on its player's line)
	static char lines[20][64];
	const char *ptrs[20]; int gold[20]; int n = 0;
	auto add = [&](bool g, const char *fmt, ...) {
		va_list ap; va_start(ap, fmt); vsnprintf(lines[n], sizeof lines[n], fmt, ap); va_end(ap);
		ptrs[n] = lines[n]; gold[n] = g; n++;
	};
	add(true, "MATCH OVER");
	add(false, "%s", game_type_name(n64_gun_game ? (int) N64_GAME_GUN_GAME : n64_infection ? (int) (n64_predator ? N64_GAME_PREDATOR : n64_fat_kid ? N64_GAME_FAT_KID : N64_GAME_INFECTION) : GET_GAME_TYPE()));
	const bool timed = GET_GAME_TYPE() != _game_of_kill_monsters && GET_GAME_TYPE() != _game_of_cooperative_play;	// (time on the hill, with the ball, ...)
	if (n64_team_game) {	// the winning side first, each with its players under it
		static const struct { short team; const char *name; } k_sides[2] = { { N64_TEAM_RED, "RED TEAM" }, { N64_TEAM_BLUE, "BLUE TEAM" } };
		short kills[2], deaths[2];
		long ranking[2];
		for (int s = 0; s < 2; s++) ranking[s] = n64_team_ranking(k_sides[s].team, &kills[s], &deaths[s]);
		const int first = ranking[1] > ranking[0];
		if (ranking[0] == ranking[1]) add(true, "A DRAW"); else add(true, "%s WINS", k_sides[first].name);
		if (!many) add(false, "");
		for (int i = 0; i < 2; i++) {
			const int s = i ? !first : first;
			char score[32];
			calculate_ranking_text(score, ranking[s]);
			if (timed && many) add(true, "%s   %s", k_sides[s].name, score);
			else add(true, "%s   %d KILLS   %d DEATHS", k_sides[s].name, (int) kills[s], (int) deaths[s]);
			if (timed && !many) add(true, "SCORE %s", score);
			for (auto &r : rows) {
				const player_data *p = get_player_data(r.player);
				if (p->team == k_sides[s].team) add(false, "%s   %d KILLS   %d DEATHS", p->name, (int) r.kills, (int) r.deaths);
			}
		}
	} else {
	if (n64_gun_game) { if (rows.size() > 1 && rows[0].ranking == rows[1].ranking) add(true, "A DRAW"); else add(true, "%s WINS", get_player_data(rows[0].player)->name); }
	else add(n64_infection, !n64_infection ? "" : n64_infection_survivors() ? "THE SURVIVORS WIN" : n64_predator ? (n64_infection_predators() > 1 ? "THE PREDATORS WIN" : "THE PREDATOR WINS") : "EVERYONE IS INFECTED");
	for (size_t k = 0; k < rows.size(); k++) {
		const player_data *p = get_player_data(rows[k].player);
		if (n64_gun_game) { add(k == 0, "%d. %s   GUN %d OF %d   %d KILLS", (int) k + 1, p->name, n64_gun_game_gun(rows[k].player), n64_gun_game_guns(), (int) rows[k].kills); continue; }
		if (n64_infection) { const int t = n64_infection_lived(rows[k].player); add(k == 0, "%d. %s   %d:%02d   %d KILLS", (int) k + 1, p->name, t / 60, t % 60, (int) rows[k].kills); continue; }
		char score[32];
		calculate_ranking_text(score, rows[k].ranking);
		if (timed && many) { add(k == 0, "%d. %s   %s", (int) k + 1, p->name, score); continue; }
		add(k == 0, "%d. %s   %d KILLS   %d DEATHS", (int) k + 1, p->name, (int) rows[k].kills, (int) rows[k].deaths);
		if (timed) add(k == 0, "SCORE %s", score);
	}
	}
	add(false, "");
	add(false, "PRESS A");
	const uint32_t t0 = SDL_GetTicks();
	uint32_t prev[4] = { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff };	// (each controller's own: one held down doesn't stop the others)
	// drawn once into each of the two screen buffers, then left showing: redrawn
	// every pass (clearing, text, writing it all out of the cache), the loop
	// was slow enough to stutter the sound
	for (int drawn = 0;; ) {
		if (drawn < (n64_low_ram ? 1 : 2)) {	// (4 MB: one buffer, on show: drawn again it blinked)
			sdl_n64_text_logo = 1; sdl_n64_text_screen(ptrs, gold, n); sdl_n64_text_logo = 0; drawn++;
			if (drawn == 1) n64_menu_sound(_snd_computer_interface_logon);	// (as a terminal comes on: the user's wish)
		}
		else sdl_n64_idle();
		sdl_n64_poll_pads();
		const uint32_t m = PAD_A | PAD_B | PAD_START;
		bool pressed = false;	// by any player (the user's wish)
		for (int i = 0; i < 4; i++) {
			uint32_t b = 0; int sx, sy;
			sdl_n64_pad_state(i, &b, &sx, &sy);
			if ((b & m) && !(prev[i] & m)) pressed = true;
			prev[i] = b;
		}
		if (pressed && SDL_GetTicks() - t0 > 700) break;
		sdl_n64_audio_pump();
	}
}

/* The end of a Survival game, once booted again (interface.cpp): the score on
 * the main menu's turning background, in the pause menu's box (the user's
 * choice: no title), until a button. They then fade out and the menu's title,
 * items and logo fade in (true: cut to the
 * menu; false: no such background, shown plainly, the menu fades in itself) */
extern "C" int n64_survival_result(int score, int *best);	// sdl2-n64: keeps the best score; 1: it's this one, 2: the reward's been earned
bool n64_survival_over_screen(int score)
{
	char num[16], record[32];
	snprintf(num, sizeof num, "%d", score);
	int best = 0;
	extern bool n64_over_best;	// interface.cpp (kept as the game ended: asked again here, it isn't better than itself)
	const int result = n64_survival_result(score, &best) | n64_over_best;
	if (result & 1) snprintf(record, sizeof record, "NEW BEST SCORE!");
	else snprintf(record, sizeof record, "Best Score: %d", best);
	const char *const reward = result & 2 ? "UNLIMITED AMMO CHEAT UNLOCKED" : "";	// (nothing before it's earned: the user's choice)
	const bool spin = spin_load();
	std::vector<sdl_n64_text_layer> layers;
	std::vector<rec_mask> masks;
	std::vector<int> solid;	// how solid each is, before any fading
	if (spin) {
		extern bool draw_clip_rect_active;
		draw_clip_rect_active = false;
		rec_begin(&layers, &masks);
		static const uint8 green[3] = { 0, 255, 0 }, dim[3] = { 96, 200, 96 }, white[3] = { 255, 255, 255 };	// (the pause menu's)
		const int h = *reward ? 122 : 102, y = 120 - h / 2;
		box_layers(160 - 118, y, 236, h, 18);
		auto say = [&](const char *s, int at, const uint8 *c, int size) { g_text_rgb = c; text(s, 160, y + at, 0, true, size); };
		say("Game over.", 23, green, 14);
		say("Final Score:", 49, dim, 11);
		say(num, 69, white, 14);
		say(record, 88, result & 1 ? green : dim, 11);
		if (*reward) say(reward, 109, green, 9);
		g_text_rgb = nullptr;
		rec_end();
		for (auto &l : layers) solid.push_back(255 - (l.rgb >> 24));
	}
	const char *lines[7] = { "Game over.", "", "Final Score:", num, record, "", reward };
	const int gold[7] = { 1, 0, 0, 1, result & 1, 0, (result & 2) != 0 };
	enum { IN_MS = 600, OUT_MS = 300, HOLD_MS = 700 };
	const uint32_t m = PAD_A | PAD_B | PAD_START, t0 = SDL_GetTicks();
	uint32_t prev = 0xffffffff, out = 0;	// (nothing counts until released)
	for (int drawn = 0;; ) {
		const uint32_t now = SDL_GetTicks(), in = now - t0, gone = out ? now - out : 0;
		if (spin) {
			const uint32_t left = gone >= OUT_MS ? 0 : OUT_MS - gone;	// (fading out)
			for (size_t i = 0; i < layers.size(); i++) layers[i].rgb = (layers[i].rgb & 0xFFFFFF) | (255 - solid[i] * left / OUT_MS) << 24;
			spin_present(layers, false, nullptr, 0, 0, 0, 0, 0, in >= IN_MS ? 0 : (int) (255 - in * 255 / IN_MS));
		}
		else if (drawn < 2) { sdl_n64_text_screen(lines, gold, 7); drawn++; }
		else sdl_n64_idle();
		Music::instance()->Idle();
		sdl_n64_audio_pump();
		sdl_n64_poll_pads();
		uint32_t b = 0; int sx, sy;
		sdl_n64_pad_state(0, &b, &sx, &sy);
		if (!out && in > HOLD_MS && (b & m) && !(prev & m)) { out = now ? now : 1; n64_menu_sound(_snd_computer_interface_page); }
		prev = b;
		if (gone >= OUT_MS && (!(b & m) || gone > 2000)) break;	// (let go first: the press isn't the menu's too)
	}
	free_masks(masks);
	g_logo_fades_in = spin;
	return spin;
}
