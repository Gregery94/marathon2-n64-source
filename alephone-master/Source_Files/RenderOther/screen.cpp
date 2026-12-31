/*

	Copyright (C) 1991-2001 and beyond by Bungie Studios, Inc.
	and the "Aleph One" developers.
 
	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	This license is contained in the file "COPYING",
	which is included with this source code; it is available online at
	http://www.gnu.org/licenses/gpl.html

*/

/*
 *  screen_sdl.cpp - Screen management, SDL implementation
 *
 *  Written in 2000 by Christian Bauer
 * 
 *  Loren Petrich, Dec 23, 2000; moved shared content into screen_shared.cpp
 */
#include "cseries.h"
#ifdef A1_N64
#include "n64_bots.h"	// N64: computer players (src/bots_n64.cpp)
#endif

#include <math.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_OPENGL
#include "OGL_Headers.h"
#include "OGL_Blitter.h"
#include "OGL_Faders.h"
#include "OGL_Textures.h"
#endif

#include "world.h"
#include "map.h"
#include "render.h"
#include "shell.h"
#include "interface.h"
#include "interpolated_world.h"
#include "player.h"
#include "overhead_map.h"
#include "fades.h"
#include "game_window.h"
#include "screen.h"
#include "preferences.h"
#include "computer_interface.h"
#include "Crosshairs.h"
#include "OGL_Render.h"
#include "ViewControl.h"
#include "screen_drawing.h"
#include "mouse.h"
#include "network.h"
#include "images.h"
#include "motion_sensor.h"
#include "Logging.h"

#include "sdl_fonts.h"

#include "lua_script.h"
#include "lua_hud_script.h"
#include "HUDRenderer_Lua.h"
#include "Movie.h"
#include "shell_options.h"

#include <algorithm>

#if defined(__WIN32__) || (defined(__MACH__) && defined(__APPLE__))
#define MUST_RELOAD_VIEW_CONTEXT
#endif

// Global variables
static SDL_Surface *main_surface;	// Main (display) surface
#ifdef A1_N64
extern "C" int n64_low_ram;	// sdl2-n64: no Expansion Pak
#endif
static SDL_Window *main_screen;
static SDL_Renderer *main_render;
static SDL_Texture *main_texture;

// Rendering buffer for the main view, the overhead map, and the terminals.
// The HUD has a separate buffer.
// It is initialized to NULL so as to allow its initing to be lazy.
SDL_Surface *world_pixels = NULL;
SDL_Surface *world_pixels_corrected = NULL;
SDL_Surface *HUD_Buffer = NULL;
SDL_Surface *Term_Buffer = NULL;
SDL_Surface *Intro_Buffer = NULL; // intro screens, main menu, chapters, credits, etc.
SDL_Surface *Intro_Buffer_corrected = NULL;
bool intro_buffer_changed = false;
SDL_Surface *Map_Buffer = NULL;

// A bitmap_definition view of world_pixels for software rendering
static bitmap_definition_buffer software_render_dest;

#ifdef HAVE_OPENGL
static OGL_Blitter Term_Blitter;
static OGL_Blitter Intro_Blitter;
#endif

// Initial gamma table
bool default_gamma_inited = false;
uint16 default_gamma_r[256];
uint16 default_gamma_g[256];
uint16 default_gamma_b[256];
uint16 current_gamma_r[256];
uint16 current_gamma_g[256];
uint16 current_gamma_b[256];
bool using_default_gamma = true;

static bool PrevFullscreen = false;
static bool in_game = false;	// Flag: menu (fixed 640x480) or in-game (variable size) display

static int failed_multisamples = 0;		// remember when GL multisample setting didn't succeed
static bool passed_shader = false;      // remember when we passed Shader tests

#include "screen_shared.h"

using namespace alephone;

Screen Screen::m_instance;


// Prototypes
static bool need_mode_change(int window_width, int window_height, int log_width, int log_height, int depth, bool nogl);
static void change_screen_mode(int width, int height, int depth, bool nogl, bool force_menu, bool force_resize_hud = false);
static bool get_auto_resolution_size(short *w, short *h, struct screen_mode_data *mode);
static void build_sdl_color_table(const color_table *color_table, SDL_Color *colors);
static void reallocate_world_pixels(int width, int height);
static void reallocate_map_pixels(int width, int height);
static void apply_gamma(SDL_Surface *src, SDL_Surface *dst);
static void update_screen(SDL_Rect &source, SDL_Rect &destination, bool hi_rez, bool every_other_line);
static void update_fps_display(SDL_Surface *s);
static void DisplayPosition(SDL_Surface *s);
static void DisplayMessages(SDL_Surface *s);
static void DrawSurface(SDL_Surface *s, SDL_Rect &dest_rect, SDL_Rect &src_rect);
static void clear_screen_margin();

SDL_PixelFormat pixel_format_16, pixel_format_32;

// Screen, menu and world buffers: 32-bit on desktop. On the N64 they are
// 16-bit (the console shows 16-bit colour) to save about 1.2 MB each.
#if defined(A1_N64) && defined(N64_RDP)
// the RDP draws the 3D view straight into the screen surface, in its RGBA5551 format
#define A1_SCREEN_BUFFER_FORMAT 16, 0xF800, 0x07C0, 0x003E, 0
#elif defined(A1_N64)
#define A1_SCREEN_BUFFER_FORMAT 16, pixel_format_16.Rmask, pixel_format_16.Gmask, pixel_format_16.Bmask, 0
#else
#define A1_SCREEN_BUFFER_FORMAT 32, pixel_format_32.Rmask, pixel_format_32.Gmask, pixel_format_32.Bmask, 0
#endif

// The menus' size. On the N64, with its own title screen and menu
// (src/menu_n64.cpp, drawn at the screen's 320x240), the menus are 320x240: no
// 640x480 buffers (600 KB each) doubled and then halved again for the screen.
// Without them (e.g. Marathon 1's data), Aleph One's 640x480 pictures.
#ifdef A1_N64
extern bool n64_menu_handles(int pict);
static int menu_width() { return n64_menu_handles(1100) ? 320 : 640; }
extern "C" {
typedef struct { const uint8_t *mask; int x, y, w, h, stride; uint32_t rgb; int fine; } sdl_n64_text_layer;
void sdl_n64_present_layers(const uint16_t *bg, int bg_pitch, const sdl_n64_text_layer *l, int n, int black);	// sdl2-n64: the RDP draws the frame
}
static int menu_height() { return n64_menu_handles(1100) ? 240 : 480; }
#else
static int menu_width() { return 640; }
static int menu_height() { return 480; }
#endif

static bitmap_definition_buffer bitmap_definition_of_sdl_surface(const SDL_Surface* surface)
{
	assert(surface);
	bitmap_definition_buffer buf(/*row_count:*/ surface->h);
	auto& def = *buf.get();
	def.width = surface->w;
	def.height = surface->h;
	def.bytes_per_row = surface->pitch;
	def.flags = 0;
	def.bit_depth = surface->format->BitsPerPixel;
	def.row_addresses[0] = static_cast<pixel8*>(surface->pixels);
	precalculate_bitmap_row_addresses(&def);
	return buf;
}

// LP addition:
void start_tunnel_vision_effect(
	bool out)
{
	// LP change: doing this by setting targets
  world_view->target_field_of_view = (out && NetAllowTunnelVision()) ? TUNNEL_VISION_FIELD_OF_VIEW : 
		((current_player->extravision_duration) ? EXTRAVISION_FIELD_OF_VIEW : NORMAL_FIELD_OF_VIEW);
}

/*
 *  Initialize screen management
 */

void Screen::Initialize(screen_mode_data* mode)
//void initialize_screen(struct screen_mode_data *mode, bool ShowFreqDialog)
{
	interface_bit_depth = bit_depth = mode->bit_depth;

	if (!screen_initialized) {

		SDL_PixelFormat *pf = SDL_AllocFormat(SDL_PIXELFORMAT_RGB565);
		pixel_format_16 = *pf;
		SDL_FreeFormat(pf);
		pf = SDL_AllocFormat(SDL_PIXELFORMAT_ARGB8888);
		pixel_format_32 = *pf;
		SDL_FreeFormat(pf);

		Intro_Buffer = SDL_CreateRGBSurface(SDL_SWSURFACE, menu_width(), menu_height(), A1_SCREEN_BUFFER_FORMAT);
#ifndef A1_N64	// N64: created on first use (only needed when gamma isn't the default), saving 1.2 MB
		Intro_Buffer_corrected = SDL_CreateRGBSurface(SDL_SWSURFACE, menu_width(), menu_height(), A1_SCREEN_BUFFER_FORMAT);
#endif

		SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");

		uncorrected_color_table = (struct color_table *)malloc(sizeof(struct color_table));
		world_color_table = (struct color_table *)malloc(sizeof(struct color_table));
		visible_color_table = (struct color_table *)malloc(sizeof(struct color_table));
		interface_color_table = (struct color_table *)malloc(sizeof(struct color_table));
		assert(uncorrected_color_table && world_color_table && visible_color_table && interface_color_table);
		memset(uncorrected_color_table, 0, sizeof(struct color_table));
		memset(world_color_table, 0, sizeof(struct color_table));
		memset(visible_color_table, 0, sizeof(struct color_table));
		memset(interface_color_table, 0, sizeof(struct color_table));

		// Allocate and initialize our view_data structure
		world_view = (struct view_data *)malloc(sizeof(struct view_data));
		assert(world_view);
		world_view->field_of_view = NORMAL_FIELD_OF_VIEW; // degrees (was 74 for a long, long time)
		world_view->target_field_of_view = NORMAL_FIELD_OF_VIEW; // for no change in FOV
		world_view->overhead_map_scale = DEFAULT_OVERHEAD_MAP_SCALE;
		world_view->overhead_map_active = false;
		world_view->terminal_mode_active = false;
		world_view->horizontal_scale = 1;
		world_view->vertical_scale = 1;
		world_view->tunnel_vision_active = false;
		
		m_modes.clear();
#ifdef A1_N64
		m_modes.push_back(std::pair<int, int>(320, 240));	// the N64's display
#else
		SDL_DisplayMode desktop;
		if (SDL_GetDesktopDisplayMode(0, &desktop) == 0)
		{
			if (desktop.w >= 640 && desktop.h >= 480)
			{
				m_modes.push_back(std::pair<int, int>(desktop.w, desktop.h));
			}
		}
		if (m_modes.empty())
		{
			// assume a decent screen size
			m_modes.push_back(std::pair<int, int>(1600, 900));
		}
#endif
		
		if (1)
		{
			// insert some choices for windowed mode
			std::vector<std::pair<int, int> > common_modes;
			common_modes.push_back(std::pair<int, int>(1920, 1080));
			common_modes.push_back(std::pair<int, int>(1600, 900));
			common_modes.push_back(std::pair<int, int>(1200, 900));
			common_modes.push_back(std::pair<int, int>(1366, 768));
			common_modes.push_back(std::pair<int, int>(1280, 720));
			common_modes.push_back(std::pair<int, int>(960, 720));
			common_modes.push_back(std::pair<int, int>(800, 600));
			common_modes.push_back(std::pair<int, int>(640, 480));
			common_modes.push_back(std::pair<int, int>(480, 240));
			common_modes.push_back(std::pair<int, int>(320, 160));
			
			for (std::vector<std::pair<int, int> >::const_iterator it = common_modes.begin(); it != common_modes.end(); ++it)
			{
				if (it->first <= m_modes[0].first && it->second <= m_modes[0].second && !(it->first == m_modes[0].first && it->second == m_modes[0].second))
				{
					m_modes.push_back(*it);
				}
			}
		}

		// insert custom mode if it's in the prefs
		if (graphics_preferences->screen_mode.width <= m_modes[0].first && graphics_preferences->screen_mode.height <= m_modes[0].second)
		{
			// sort it into the list
			for (std::vector<std::pair<int, int> >::iterator it = m_modes.begin(); it != m_modes.end(); ++it)
			{
				if (graphics_preferences->screen_mode.width >= it->first && graphics_preferences->screen_mode.height >= it->second)
				{
					if (graphics_preferences->screen_mode.width != it->first || graphics_preferences->screen_mode.height != it->second)
					{
						m_modes.insert(it, std::pair<int, int>(graphics_preferences->screen_mode.width, graphics_preferences->screen_mode.height));
					}
					break;
				}
			}
		}

		// these are not validated in graphics prefs because
		// SDL is not initialized yet when prefs load, so
		// validate them here
		if (Screen::instance()->FindMode(graphics_preferences->screen_mode.width, graphics_preferences->screen_mode.height) < 0)
		{
#ifdef A1_N64
			graphics_preferences->screen_mode.width = 320;
			graphics_preferences->screen_mode.height = 240;
#else
			graphics_preferences->screen_mode.width = 640;
			graphics_preferences->screen_mode.height = 480;
#endif
			write_preferences();
		}
	} else {

		unload_all_collections();
		if (world_pixels)
			SDL_FreeSurface(world_pixels);
		if (world_pixels_corrected)
			SDL_FreeSurface(world_pixels_corrected);
	}
	world_pixels = NULL;
	world_pixels_corrected = NULL;

	screen_mode = *mode;
	change_screen_mode(&screen_mode, true);
	screen_initialized = true;

}

int Screen::height()
{
	return MainScreenLogicalHeight();
}

int Screen::width()
{
	return MainScreenLogicalWidth();
}

float Screen::pixel_scale()
{
	return MainScreenPixelScale();
}

#ifdef A1_N64
#define A1_MIN_GAME_WIDTH 320	// in-game minimum; menus stay 640x480
#define A1_MIN_GAME_HEIGHT 240
#else
#define A1_MIN_GAME_WIDTH 640
#define A1_MIN_GAME_HEIGHT 480
#endif

int Screen::window_height()
{
	return std::max(static_cast<short>(A1_MIN_GAME_HEIGHT), screen_mode.height);
}

int Screen::window_width()
{
	return std::max(static_cast<short>(A1_MIN_GAME_WIDTH), screen_mode.width);
}

bool Screen::hud()
{
	return screen_mode.hud;
}

bool Screen::lua_hud()
{
	return screen_mode.hud && LuaHUDRunning();
}

bool Screen::openGL()
{
	return screen_mode.acceleration != _no_acceleration;
}

bool Screen::fifty_percent()
{
#ifdef A1_N64	// a 240-line screen is the N64's real size, not the old "smaller view" setting
	return false;
#endif
	return screen_mode.height == 160;
}

bool Screen::seventyfive_percent()
{
#ifdef A1_N64
	return false;
#endif
	return screen_mode.height == 240;
}

SDL_Rect Screen::window_rect()
{
	SDL_Rect r;
	r.w = window_width();
	r.h = window_height();
	r.x = (width() - r.w) / 2;
	r.y = (height() - r.h) / 2;
	return r;
}

SDL_Rect Screen::OpenGLViewPort()
{
	return m_viewport_rect;
}

SDL_Rect Screen::view_rect()
{
	SDL_Rect r;
	if (lua_hud())
	{
		r.x = lua_view_rect.x + (width() - window_width()) / 2;
		r.y = lua_view_rect.y + (height() - window_height()) / 2;
		r.w = MIN(lua_view_rect.w, window_width() - lua_view_rect.x);
		r.h = MIN(lua_view_rect.h, window_height() - lua_view_rect.y);
	}
	else if (!hud())
	{
		r.x = (width() - window_width()) / 2;
		r.y = (height() - window_height()) / 2;
		r.w = window_width();
		r.h = window_height();
	}
	else
	{
		int available_height = window_height() - hud_rect().h;
		if (window_width() > available_height * 2)
		{
			r.w = available_height * 2;
			r.h = available_height;
		}
		else
		{
			r.w = window_width();
			r.h = window_width() / 2;
		}
		r.x = (width() - r.w) / 2;
		r.y = (height() - window_height()) / 2 + (available_height - r.h) / 2;
	}

	if (fifty_percent())
	{
		r.y += r.h / 4;
		r.x += r.w / 4;
		r.w /= 2;
		r.h /= 2;
	}
	else if (seventyfive_percent())
	{
		r.y += r.h / 8;
		r.x += r.w / 8;
		r.w = r.w * 3 / 4;
		r.h = r.h * 3 / 4;
	}

	return r;
}

SDL_Rect Screen::map_rect()
{
	SDL_Rect r;
	if (lua_hud())
    {
		r.x = lua_map_rect.x + (width() - window_width()) / 2;
		r.y = lua_map_rect.y + (height() - window_height()) / 2;
		r.w = MIN(lua_map_rect.w, window_width() - lua_map_rect.x);
		r.h = MIN(lua_map_rect.h, window_height() - lua_map_rect.y);
        return r;
    }
	if (map_is_translucent())
		return view_rect();
	
	r.w = window_width();
	r.h = window_height();
	if (hud()) 
		r.h -= hud_rect().h;

	r.x = (width() - window_width()) / 2;
	r.y = (height() - window_height()) / 2;

	return r;
}

SDL_Rect Screen::term_rect()
{
	int wh = window_height();
	int ww = window_width();
	int wx = (width() - ww)/2;
	int wy = (height() - wh)/2;
	
	if (lua_hud())
	{
		wx += lua_term_rect.x;
		wy += lua_term_rect.y;
		ww = MIN(lua_term_rect.w, ww - lua_term_rect.x);
		wh = MIN(lua_term_rect.h, wh - lua_term_rect.y);
	}
	
	SDL_Rect r;
	
	int available_height = wh;
	if (hud() && !lua_hud())
		available_height -= hud_rect().h;
	
	screen_rectangle *term_rect = get_interface_rectangle(_terminal_screen_rect);
	r.w = RECTANGLE_WIDTH(term_rect);
	r.h = RECTANGLE_HEIGHT(term_rect);
	float aspect = r.w / static_cast<float>(r.h);
	switch (screen_mode.term_scale_level)
	{
		case 1:
			if (available_height >= (r.h * 2) && ww >= (r.w * 2))
				r.w *= 2;
			break;
		case 2:
			r.w = std::min(ww, std::max(static_cast<int>(r.w), static_cast<int>(aspect * available_height)));
			break;
	}
#ifdef A1_N64
	if (r.w > ww) r.w = ww;	// (the 640x480 layout, 576 wide: the pause menu's dimming would write outside the 320x240 picture)
#endif
	r.h = r.w / aspect;
	r.x = wx + (ww - r.w) / 2;
	r.y = wy + (available_height - r.h) / 2;

	return r;
}

SDL_Rect Screen::hud_rect()
{
	SDL_Rect r;
	r.w = 640;
	switch (screen_mode.hud_scale_level)
	{
		case 1:
			if (window_height() >= 960 && window_width() >= 1280)
				r.w *= 2;
			break;
		case 2:
			r.w = std::min(window_width(), std::max(640, 4 * window_height() / 3));
			break;
	}
	r.h = r.w / 4;
	r.x = (width() - r.w) / 2;
	r.y = window_height() - r.h + (height() - window_height()) / 2;

	return r;
}

void Screen::bound_screen(bool in_game)
{
	SDL_Rect r = { 0, 0, in_game ? window_width() : menu_width(), in_game ? window_height() : menu_height() };
	bound_screen_to_rect(r, in_game);
}

void Screen::bound_screen_to_rect(SDL_Rect &r, bool in_game)
{
#ifdef HAVE_OPENGL
	if (MainScreenIsOpenGL())
	{
		int pixw = MainScreenPixelWidth();
		int pixh = MainScreenPixelHeight();
		int virw = in_game ? window_width() : 640;
		int virh = in_game ? window_height() : 480;
		
		float vscale = MIN(pixw / static_cast<float>(virw), pixh / static_cast<float>(virh));

		short ui_scale = screen_mode.ui_scale_level;
		if (!in_game && (ui_scale > 0 && ui_scale < 5)) {
			vscale = std::max(std::min(floorf(vscale), (float) ui_scale), 1.0f);
		}

		int vpw = static_cast<int>(r.w * vscale + 0.5f);
		int vph = static_cast<int>(r.h * vscale + 0.5f);
		int vpx = static_cast<int>(pixw/2.0f - (virw * vscale)/2.0f + (r.x * vscale) + 0.5f);
		int vpy = static_cast<int>(pixh/2.0f - (virh * vscale)/2.0f + (r.y * vscale) + 0.5f);

		glMatrixMode(GL_PROJECTION);
		glLoadIdentity();
		glViewport(vpx, pixh - vph - vpy, vpw, vph);
		m_viewport_rect.x = vpx;
		m_viewport_rect.y = pixh - vph - vpy;
		m_viewport_rect.w = vpw;
		m_viewport_rect.h = vph;
		glOrtho(0, r.w, r.h, 0, -1.0, 1.0);
		m_ortho_rect.x = m_ortho_rect.y = 0;
		m_ortho_rect.w = r.w;
		m_ortho_rect.h = r.h;
	}
#endif
}

void Screen::scissor_screen_to_rect(SDL_Rect &r)
{
#ifdef HAVE_OPENGL
	if (MainScreenIsOpenGL())
	{
		glEnable(GL_SCISSOR_TEST);
		glScissor(m_viewport_rect.x + (r.x * m_viewport_rect.w/m_ortho_rect.w),
				  m_viewport_rect.y + ((m_ortho_rect.h - r.y - r.h) * m_viewport_rect.h/m_ortho_rect.h),
				  r.w * m_viewport_rect.w/m_ortho_rect.w,
				  r.h * m_viewport_rect.h/m_ortho_rect.h);
	}
#endif
}


void Screen::window_to_screen(int &x, int &y)
{
#ifdef HAVE_OPENGL
	if (MainScreenIsOpenGL())
	{
		int winw = MainScreenWindowWidth();
		int winh = MainScreenWindowHeight();
		int virw = 640;
		int virh = 480;
		
		float wina = winw / static_cast<float>(winh);
		float vira = virw / static_cast<float>(virh);
		float scale;

		short ui_scale = screen_mode.ui_scale_level;
		if (ui_scale > 0 && ui_scale < 5)
		{
			scale = std::max(1.0f,
				std::min((float) ui_scale,
					std::min(
						floorf(winh / static_cast<float>(virh)),
						floorf(winw / static_cast<float>(virw))
			)));
		}
		else if (wina >= vira)
		{
			scale = winh / static_cast<float>(virh);
		}
		else
		{
			scale = winw / static_cast<float>(virw);
		}
		x -= (winw - (virw * scale))/2;
		y -= (winh - (virh * scale))/2;
		x /= scale;
		y /= scale;
	}
#endif
}

/*
 *  (Re)allocate off-screen buffer
 */

static void reallocate_world_pixels(int width, int height)
{
	if (world_pixels) {
		SDL_FreeSurface(world_pixels);
		world_pixels = NULL;
	}
	if (world_pixels_corrected) {
		SDL_FreeSurface(world_pixels_corrected);
		world_pixels_corrected = NULL;
	}

	switch (bit_depth)
	{
	case 8:
#if defined(A1_N64) && defined(N64_RDP)
		// 4 MB: the RDP draws the view into main_surface, and nothing draws
		// into this 8-bit buffer (75 KB): only its palette and size are used.
		// So it sits on main_surface's memory rather than having its own
		if (n64_low_ram && main_surface && (size_t) main_surface->pitch * main_surface->h >= (size_t) width * height) {
			world_pixels = SDL_CreateRGBSurfaceFrom(main_surface->pixels, width, height, 8, width, 0, 0, 0, 0);
			break;
		}
#endif
		world_pixels = SDL_CreateRGBSurface(SDL_SWSURFACE, width, height, 8, 0, 0, 0, 0);
		break;
	case 16:
		world_pixels = SDL_CreateRGBSurface(SDL_SWSURFACE, width, height, 16, pixel_format_16.Rmask, pixel_format_16.Gmask, pixel_format_16.Bmask, 0);
		break;
	default:
		world_pixels = SDL_CreateRGBSurface(SDL_SWSURFACE, width, height, A1_SCREEN_BUFFER_FORMAT);
		break;

	}

	if (world_pixels == NULL)
		alert_out_of_memory();
	else if (bit_depth == 8) {
		SDL_Color colors[256];
		build_sdl_color_table(world_color_table, colors);
		SDL_SetPaletteColors(world_pixels->format->palette, colors, 0, 256);
	} else
		world_pixels_corrected = SDL_CreateRGBSurface(SDL_SWSURFACE, width, height, world_pixels->format->BitsPerPixel, world_pixels->format->Rmask, world_pixels->format->Gmask, world_pixels->format->Bmask, 0);
}

#ifdef A1_N64
static bool n64_view_gone;	// a game has ended: the view's buffer given back
void n64_view_forget()
{
	if (world_pixels) { SDL_FreeSurface(world_pixels); world_pixels = NULL; }
	if (world_pixels_corrected) { SDL_FreeSurface(world_pixels_corrected); world_pixels_corrected = NULL; }
	if (Map_Buffer) { SDL_FreeSurface(Map_Buffer); Map_Buffer = NULL; }
	software_render_dest = bitmap_definition_buffer();
	n64_view_gone = true;
}
// The overhead map buffer is created the first time the map is drawn, not
// whenever the view size changes: most of the time it isn't shown.
static int n64_map_w, n64_map_h;
void n64_ensure_term_buffer();
void n64_ensure_map_buffer()
{
	// size it from the map's current rectangle: the size-change notice
	// (reallocate_map_pixels) doesn't always arrive, e.g. after the main menu
	{
		SDL_Rect mr = Screen::instance()->map_rect();
		if (mr.w > 0 && mr.h > 0 && (mr.w != n64_map_w || mr.h != n64_map_h)) {
			if (Map_Buffer) { SDL_FreeSurface(Map_Buffer); Map_Buffer = NULL; }
			n64_map_w = mr.w; n64_map_h = mr.h;
		}
	}
	if (Map_Buffer || n64_map_w <= 0 || n64_map_h <= 0)
		return;
	// The map and a terminal are never on screen together, so without a HUD
	// the map draws into the terminal's buffer (200 KB, reserved at level
	// start): opening the map needs no memory. Terminals redraw fully when
	// they open.
	if (!Screen::instance()->hud()) {
		n64_ensure_term_buffer();
		int bpp = main_surface->format->BytesPerPixel;
		if (Term_Buffer && (size_t)n64_map_w * bpp * n64_map_h <= (size_t)Term_Buffer->pitch * Term_Buffer->h)
			Map_Buffer = SDL_CreateRGBSurfaceFrom(Term_Buffer->pixels, n64_map_w, n64_map_h, main_surface->format->BitsPerPixel,
				n64_map_w * bpp, main_surface->format->Rmask, main_surface->format->Gmask, main_surface->format->Bmask, 0);
	}
	if (!Map_Buffer)
	Map_Buffer = SDL_CreateRGBSurface(SDL_SWSURFACE, n64_map_w, n64_map_h, main_surface->format->BitsPerPixel, main_surface->format->Rmask, main_surface->format->Gmask, main_surface->format->Bmask, 0);
	if (Map_Buffer == NULL)
		alert_out_of_memory();
	if (map_is_translucent()) {
		SDL_SetSurfaceAlphaMod(Map_Buffer, 128);
		SDL_SetColorKey(Map_Buffer, SDL_TRUE, SDL_MapRGB(Map_Buffer->format, 0, 0, 0));
	}
}
#endif

static void reallocate_map_pixels(int width, int height)
{
	if (Map_Buffer) {
		SDL_FreeSurface(Map_Buffer);
		Map_Buffer = NULL;
	}
#ifdef A1_N64
	n64_map_w = width;
	n64_map_h = height;
	return;
#endif
	Map_Buffer = SDL_CreateRGBSurface(SDL_SWSURFACE, width, height, main_surface->format->BitsPerPixel, main_surface->format->Rmask, main_surface->format->Gmask, main_surface->format->Bmask, 0);
	if (Map_Buffer == NULL)
		alert_out_of_memory();
	if (map_is_translucent()) {
		SDL_SetSurfaceAlphaMod(Map_Buffer, 128);
		SDL_SetColorKey(Map_Buffer, SDL_TRUE, SDL_MapRGB(Map_Buffer->format, 0, 0, 0));
	}
}


/*
 *  Force reload of view context
 */

void ReloadViewContext(void)
{
#ifdef HAVE_OPENGL
	if (in_game && screen_mode.acceleration != _no_acceleration)
		OGL_StartRun();
#endif
}

/*
 *  Determine if the transparent map is in use
 *  (may be disallowed for network games)
 */

#ifdef A1_N64
void n64_mirror_view(int x, int y, int w, int h);	// Rasterizer_N64.cpp: turns that part of the picture left to right
extern "C" { extern int n64_map_see_through; int n64_map_over_view = 0; }	// sdl2-n64: D-left/right's second press; ...and it's open this frame
#endif
bool map_is_translucent(void)
{
#ifdef A1_N64
	return (n64_map_see_through & 1) && n64_view_count() <= 1;	// (split screen: each view for itself, n64_render_split)
#endif
	return (screen_mode.translucent_map && NetAllowOverlayMap());
}

/*
 *  Enter game screen
 */

void enter_screen(void)
{
	if (world_view->overhead_map_active)
		set_overhead_map_status(false);
	if (world_view->terminal_mode_active)
		set_terminal_status(false);

	// Adding this view-effect resetting here since initialize_world_view() no longer resets it
	world_view->effect = NONE;
#ifdef A1_N64
	for (auto &f : n64_view_fx) f = { NONE, NONE, 0 };
#endif
	
	// Set screen to selected size
	in_game = true;
	change_screen_mode(_screentype_level);
	PrevFullscreen = screen_mode.fullscreen;

#if defined(HAVE_OPENGL) && !defined(MUST_RELOAD_VIEW_CONTEXT)
	// if MUST_RELOAD_VIEW_CONTEXT, we know this just happened in
	// change_screen_mode
	if (screen_mode.acceleration != _no_acceleration)
		OGL_StartRun();
#endif

	// Reset modifier key status
	SDL_SetModState(KMOD_NONE);
	
	Screen *scr = Screen::instance();
	int w = scr->width();
	int h = scr->height();
	int ww = scr->window_width();
	int wh = scr->window_height();
	
	scr->lua_clip_rect.x = 0;
	scr->lua_clip_rect.y = 0;
	scr->lua_clip_rect.w = w;
	scr->lua_clip_rect.h = h;
	
	scr->lua_view_rect.x = scr->lua_map_rect.x = (w - ww) / 2;
	scr->lua_view_rect.y = scr->lua_map_rect.y = (h - wh) / 2;
	scr->lua_view_rect.w = scr->lua_map_rect.w = ww;
	scr->lua_view_rect.h = scr->lua_map_rect.h = wh;

	scr->lua_text_margins.top = 0;
	scr->lua_text_margins.left = 0;
	scr->lua_text_margins.bottom = 0;
	scr->lua_text_margins.right = 0;
	
    screen_rectangle *term_rect = get_interface_rectangle(_terminal_screen_rect);
	scr->lua_term_rect.x = (w - RECTANGLE_WIDTH(term_rect)) / 2;
	scr->lua_term_rect.y = (h - RECTANGLE_HEIGHT(term_rect)) / 2;
	scr->lua_term_rect.w = RECTANGLE_WIDTH(term_rect);
	scr->lua_term_rect.h = RECTANGLE_HEIGHT(term_rect);

	L_Call_HUDResize();
}


/*
 *  Exit game screen
 */

void exit_screen(void)
{
	in_game = false;
#ifdef HAVE_OPENGL
	OGL_StopRun();
#endif
}


/*
 *  Change screen mode
 */

static bool need_mode_change(int window_width, int window_height,
							 int log_width, int log_height,
							 int depth, bool nogl)
{
	// have we set up any window at all yet?
	if (main_screen == NULL)
		return true;
	
	// are we switching to/from high-dpi?
	bool current_high_dpi = (SDL_GetWindowFlags(main_screen) & SDL_WINDOW_ALLOW_HIGHDPI);
	if (screen_mode.high_dpi != current_high_dpi) {
		return true;
	}
	
	// are we switching to/from OpenGL?
	bool wantgl = false;
	bool hasgl = MainScreenIsOpenGL();
#ifdef HAVE_OPENGL
	wantgl = !nogl && (screen_mode.acceleration != _no_acceleration);
	if (wantgl != hasgl)
		return true;
	if (wantgl) {
		// check GL-specific attributes
		int atval = 0;
		
		int want_samples = Get_OGL_ConfigureData().Multisamples;
		if (SDL_GL_GetAttribute(SDL_GL_MULTISAMPLESAMPLES, &atval) == 0) {
			if (atval != want_samples && !(want_samples == failed_multisamples && atval == 0))
				SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, want_samples);
		}
		
		int want_vsync = Get_OGL_ConfigureData().WaitForVSync ? 1 : 0;
		int has_vsync = SDL_GL_GetSwapInterval();
		if ((has_vsync == 0) != (want_vsync == 0))
			SDL_GL_SetSwapInterval(want_vsync);
	}
#endif
		
	// are we switching to/from fullscreen?
	bool current_fullscreen = (SDL_GetWindowFlags(main_screen) & SDL_WINDOW_FULLSCREEN_DESKTOP);
	if (screen_mode.fullscreen != current_fullscreen) {
		SDL_SetWindowFullscreen(main_screen, screen_mode.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
	}
	
	// are we switching resolution?
	if (!screen_mode.fullscreen) {
		int w, h;
		SDL_GetWindowSize(main_screen, &w, &h);
		if (w != window_width || h != window_height) {
			SDL_SetWindowSize(main_screen, window_width, window_height);
			SDL_SetWindowPosition(main_screen, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
		}
	}
	if (!hasgl) {
		int w, h;
		SDL_RenderGetLogicalSize(main_render, &w, &h);
		if (w != log_width || h != log_height) {
			SDL_RenderSetLogicalSize(main_render, log_width, log_height);
		}
	}

	// force rebuild of main_surface and/or main_texture, if necessary
	if (main_surface != NULL && (main_surface->w != log_width || main_surface->h != log_height)) {
		SDL_FreeSurface(main_surface);
		main_surface = NULL;
	}
	if (main_texture != NULL) {
		int w, h;
		SDL_QueryTexture(main_texture, NULL, NULL, &w, &h);
		if (w != log_width || h != log_height) {
			SDL_DestroyTexture(main_texture);
			main_texture = NULL;
		}
	}
	
	// reset title, since SDL forgets sometimes
	SDL_SetWindowTitle(main_screen, get_application_name().c_str());
	
	return false;
}

static int change_window_filter(void *ctx, SDL_Event *event)
{
	Uint32 *window_id = static_cast<Uint32 *>(ctx);
	
	if (event->type == SDL_WINDOWEVENT &&
		event->window.event == SDL_WINDOWEVENT_FOCUS_LOST &&
		event->window.windowID == *window_id)
		return 0;
	return 1;
}

#ifdef HAVE_NFD
extern bool NFD_SetDisplayPropertiesFromSDLWindow(SDL_Window*);
#endif
static void change_screen_mode(int width, int height, int depth, bool nogl, bool force_menu, bool force_resize_hud)
{
	int prev_width = 0;
	int prev_height = 0;
	if (main_surface)
	{
		prev_width = main_surface->w;
		prev_height = main_surface->h;
	}
	
	int vmode_height = height;
	int vmode_width = width;
	uint32 flags = (screen_mode.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
	if (screen_mode.high_dpi)
		flags |= SDL_WINDOW_ALLOW_HIGHDPI;
	
	int sdl_width = (flags & SDL_WINDOW_FULLSCREEN_DESKTOP) ? 0 : vmode_width;
	int sdl_height = (flags & SDL_WINDOW_FULLSCREEN_DESKTOP) ? 0 : vmode_height;
	if (force_menu && (screen_mode.ui_scale_level == 0 || screen_mode.acceleration == _no_acceleration))
	{
		vmode_width = menu_width();
		vmode_height = menu_height();
	}
	
//#ifdef HAVE_OPENGL
//	if (!context_created && !nogl && screen_mode.acceleration != _no_acceleration) {
//		SDL_GL_CreateContext(main_screen);
//		context_created = true;
//	}
//#endif
//	if (nogl || screen_mode.acceleration == _no_acceleration) {
//		main_render = SDL_CreateRenderer(main_screen, -1, 0);
//		SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
//		SDL_RenderSetLogicalSize(main_render, vmode_width, vmode_height);
//		main_texture = SDL_CreateTexture(main_render, pixel_format_32.format, SDL_TEXTUREACCESS_STREAMING, vmode_width, vmode_height);
//	}
//	main_surface = SDL_CreateRGBSurface(SDL_SWSURFACE, vmode_width, vmode_height, A1_SCREEN_BUFFER_FORMAT);

	
	if (nogl || screen_mode.acceleration == _no_acceleration) {
		switch (graphics_preferences->software_sdl_driver) {
			case _sw_driver_none:
				SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
				break;
			case _sw_driver_opengl:
				SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
				break;
			case _sw_driver_direct3d:
				SDL_SetHint(SDL_HINT_RENDER_DRIVER, "direct3d");
				break;
			case _sw_driver_default:
			default:
				SDL_SetHint(SDL_HINT_RENDER_DRIVER, "");
				break;
		}
	}
	
	if (need_mode_change(sdl_width, sdl_height, vmode_width, vmode_height, depth, nogl)) {
#ifdef HAVE_OPENGL
	if (!nogl && screen_mode.acceleration != _no_acceleration) {
		passed_shader = false;
		flags |= SDL_WINDOW_OPENGL;
		SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
		SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
		SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
		SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
		SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
		SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
		if (Get_OGL_ConfigureData().Multisamples > 0) {
			SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 1);
			SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, Get_OGL_ConfigureData().Multisamples);
		} else {
			SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 0);
			SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, 0);
		}
		SDL_GL_SetSwapInterval(Get_OGL_ConfigureData().WaitForVSync ? 1 : 0);
	}
#endif 

		
		if (main_surface != NULL) {
			SDL_FreeSurface(main_surface);
			main_surface = NULL;
		}
		if (main_texture != NULL) {
			SDL_DestroyTexture(main_texture);
			main_texture = NULL;
		}
		if (main_render != NULL) {
			SDL_DestroyRenderer(main_render);
			main_render = NULL;
		}
	if (main_screen != NULL) {
		Uint32 window_id = SDL_GetWindowID(main_screen);
	    SDL_DestroyWindow(main_screen);
		main_screen = NULL;
		SDL_FilterEvents(change_window_filter, &window_id);
	}
	main_screen = SDL_CreateWindow(get_application_name().c_str(),
								   SDL_WINDOWPOS_CENTERED,
								   SDL_WINDOWPOS_CENTERED,
								   sdl_width, sdl_height,
								   flags);

	bool context_created = false;
#ifdef HAVE_OPENGL
	if (main_screen == NULL && !nogl && screen_mode.acceleration != _no_acceleration && Get_OGL_ConfigureData().Multisamples > 0) {
		// retry with multisampling off
		SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 0);
		SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, 0);
		main_screen = SDL_CreateWindow(get_application_name().c_str(),
									   SDL_WINDOWPOS_CENTERED,
									   SDL_WINDOWPOS_CENTERED,
									   sdl_width, sdl_height,
									   flags);
		if (main_screen)
			failed_multisamples = Get_OGL_ConfigureData().Multisamples;
	}
#endif
	if (main_screen == NULL && !nogl && screen_mode.acceleration != _no_acceleration) {
		fprintf(stderr, "WARNING: Failed to initialize OpenGL with 24 bit depth\n");
		fprintf(stderr, "WARNING: Retrying with 16 bit depth\n");
		SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 16);
		SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
		main_screen = SDL_CreateWindow(get_application_name().c_str(),
									   SDL_WINDOWPOS_CENTERED,
									   SDL_WINDOWPOS_CENTERED,
									   sdl_width, sdl_height,
									   flags);
		if (main_screen)
			logWarning("Stencil buffer is not available");
	}
	if (main_screen != NULL && !nogl && screen_mode.acceleration == _opengl_acceleration)
	{
		// see if we can actually run shaders
		if (!context_created) {
			SDL_GL_CreateContext(main_screen);
			context_created = true;
		}
#if defined (__WIN32__) && (HAVE_OPENGL)
		glewInit();
#endif
		if (!OGL_CheckExtension("GL_ARB_vertex_shader") || !OGL_CheckExtension("GL_ARB_fragment_shader") || !OGL_CheckExtension("GL_ARB_shader_objects") || !OGL_CheckExtension("GL_ARB_shading_language_100"))
		{
			logWarning("OpenGL (Shader) renderer is not available");
			fprintf(stderr, "WARNING: Failed to initialize OpenGL renderer\n");
			fprintf(stderr, "WARNING: Retrying with Software renderer\n");
			screen_mode.acceleration = graphics_preferences->screen_mode.acceleration = _no_acceleration;
			main_screen = SDL_CreateWindow(get_application_name().c_str(),
										   SDL_WINDOWPOS_CENTERED,
										   SDL_WINDOWPOS_CENTERED,
										   sdl_width, sdl_height,
										   flags);
		}
		else
		{
			passed_shader = true;
		}
	}
//#endif

	if (main_screen == NULL) {
		fprintf(stderr, "Can't open video display (%s)\n", SDL_GetError());
#ifdef HAVE_OPENGL
		fprintf(stderr, "WARNING: Failed to initialize OpenGL with 24 bit colour\n");
		fprintf(stderr, "WARNING: Retrying with 16 bit colour\n");
		logWarning("Trying OpenGL 16-bit mode");
		
		SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 5);
 		SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 5);
		SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 5);

		main_screen = SDL_CreateWindow(get_application_name().c_str(),
									   SDL_WINDOWPOS_CENTERED,
									   SDL_WINDOWPOS_CENTERED,
									   sdl_width, sdl_height,
									   flags);
#endif
	}
	if (main_screen == NULL && (flags & SDL_WINDOW_FULLSCREEN_DESKTOP)) {
		fprintf(stderr, "Can't open video display (%s)\n", SDL_GetError());
		fprintf(stderr, "WARNING: Trying in windowed mode");
		logWarning("Trying windowed mode");
		uint32 tempflags = flags & SDL_WINDOW_FULLSCREEN_DESKTOP;
		main_screen = SDL_CreateWindow(get_application_name().c_str(),
									   SDL_WINDOWPOS_CENTERED,
									   SDL_WINDOWPOS_CENTERED,
									   vmode_width, vmode_height,
									   tempflags);
		if (main_screen) {
			screen_mode.fullscreen = graphics_preferences->screen_mode.fullscreen = false;
		}
	}
	if (main_screen == NULL && (flags & SDL_WINDOW_OPENGL)) {
		fprintf(stderr, "Can't open video display (%s)\n", SDL_GetError());
		fprintf(stderr, "WARNING: Trying in software mode");
		logWarning("Trying software mode");
		uint32 tempflags = (flags & ~SDL_WINDOW_OPENGL) | SDL_SWSURFACE;
		main_screen = SDL_CreateWindow(get_application_name().c_str(),
									   SDL_WINDOWPOS_CENTERED,
									   SDL_WINDOWPOS_CENTERED,
									   sdl_width, sdl_height,
									   tempflags);
		if (main_screen) {
			screen_mode.acceleration = graphics_preferences->screen_mode.acceleration = _no_acceleration;
		}
	}
	if (main_screen == NULL && (flags & (SDL_WINDOW_FULLSCREEN_DESKTOP|SDL_WINDOW_OPENGL))) {
		fprintf(stderr, "Can't open video display (%s)\n", SDL_GetError());
		fprintf(stderr, "WARNING: Trying in software windowed mode");
		logWarning("Trying software windowed mode");
		uint32 tempflags = (flags & ~(SDL_WINDOW_OPENGL|SDL_WINDOW_FULLSCREEN_DESKTOP)) | SDL_SWSURFACE;
		main_screen = SDL_CreateWindow(get_application_name().c_str(),
									   SDL_WINDOWPOS_CENTERED,
									   SDL_WINDOWPOS_CENTERED,
									   vmode_width, vmode_height,
									   tempflags);
		if (main_screen) {
			screen_mode.acceleration = graphics_preferences->screen_mode.acceleration = _no_acceleration;
			screen_mode.fullscreen = graphics_preferences->screen_mode.fullscreen = false;
		}
	}
	if (main_screen == NULL) {
		fprintf(stderr, "Can't open video display (%s)\n", SDL_GetError());
		fprintf(stderr, "ERROR: Unable to find working display mode");
		logWarning("Unable to find working display mode; exiting");
		vhalt("Cannot find a working video mode.");
	}

#ifdef HAVE_NFD
    NFD_SetDisplayPropertiesFromSDLWindow(main_screen);
#endif
#ifdef HAVE_OPENGL
	if (!context_created && !nogl && screen_mode.acceleration != _no_acceleration) {
		SDL_GL_CreateContext(main_screen);
		context_created = true;
	}
#endif
	} // end if need_window
	if (nogl || screen_mode.acceleration == _no_acceleration) {
		if (!main_render) {
			main_render = SDL_CreateRenderer(main_screen, -1, 0);
			SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
			SDL_RenderSetLogicalSize(main_render, vmode_width, vmode_height);
			main_texture = SDL_CreateTexture(main_render, pixel_format_32.format, SDL_TEXTUREACCESS_STREAMING, vmode_width, vmode_height);
		} else if (!main_texture) {
			main_texture = SDL_CreateTexture(main_render, pixel_format_32.format, SDL_TEXTUREACCESS_STREAMING, vmode_width, vmode_height);
		}
	}
	if (!main_surface) {
		main_surface = SDL_CreateRGBSurface(SDL_SWSURFACE, vmode_width, vmode_height, A1_SCREEN_BUFFER_FORMAT);
	}
#ifdef MUST_RELOAD_VIEW_CONTEXT
	if (!nogl && screen_mode.acceleration != _no_acceleration) 
		ReloadViewContext();
#endif
	if (depth == 8) {
	        SDL_Color colors[256];
		build_sdl_color_table(interface_color_table, colors);
		SDL_SetPaletteColors(main_surface->format->palette, colors, 0, 256);
	}
	if (HUD_Buffer) {
		SDL_FreeSurface(HUD_Buffer);
		HUD_Buffer = NULL;
	}
#ifdef A1_N64
	// Without a HUD the terminal buffer is created once at level start
	// (marathon2.cpp), before memory fragments, and its size never changes:
	// keep it. (With a HUD it borrows the HUD buffer's rows, freed above.)
	if (Term_Buffer && Screen::instance()->hud())
		Term_Buffer = NULL;
	if (false)
#endif
	if (Term_Buffer) {
		SDL_FreeSurface(Term_Buffer);
		Term_Buffer = NULL;
	}

#ifndef A1_N64	// N64: created when a terminal is first drawn (n64_ensure_term_buffer), saving 800 KB until then
    screen_rectangle *term_rect = get_interface_rectangle(_terminal_screen_rect);
	Term_Buffer = SDL_CreateRGBSurface(SDL_SWSURFACE, RECTANGLE_WIDTH(term_rect), RECTANGLE_HEIGHT(term_rect), 32, pixel_format_32.Rmask, pixel_format_32.Gmask, pixel_format_32.Bmask, pixel_format_32.Amask);
#endif

#ifdef HAVE_OPENGL
	if (!nogl && screen_mode.acceleration != _no_acceleration) {
		static bool gl_info_printed = false;
		if (!gl_info_printed)
		{
			printf("GL_VENDOR: %s\n", glGetString(GL_VENDOR));
			printf("GL_RENDERER: %s\n", glGetString(GL_RENDERER));
			printf("GL_VERSION: %s\n", glGetString(GL_VERSION));
//		const char *gl_extensions = (const char *)glGetString(GL_EXTENSIONS);
//		printf("GL_EXTENSIONS: %s\n", gl_extensions);
			gl_info_printed = true;
		}
		int pixw = MainScreenPixelWidth();
		int pixh = MainScreenPixelHeight();
		glScissor(0, 0, pixw, pixh);
		glViewport(0, 0, pixw, pixh);
		
		OGL_ClearScreen();
		glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
#ifdef __WIN32__
		clear_screen();
#endif
	}
#endif

	if (in_game && (screen_mode.hud && (prev_width != main_surface->w || prev_height != main_surface->h)) || force_resize_hud)
	{
		L_Call_HUDResize();
	}
}

bool get_auto_resolution_size(short *w, short *h, struct screen_mode_data *mode)
{
	if (screen_mode.auto_resolution)
	{
		short width = Screen::instance()->ModeWidth(0);
		short height = Screen::instance()->ModeHeight(0);
		// in windowed mode, use a window one step down from fullscreen size
		if (!screen_mode.fullscreen &&
			((width > 640) || (height > 480)) &&
			(Screen::instance()->GetModes().size() > 1))
		{
			width = Screen::instance()->ModeWidth(1);
			height = Screen::instance()->ModeHeight(1);
		}
		if (w)
			*w = width;
		if (h)
			*h = height;
		if (mode)
		{
			mode->width = width;
			mode->height = height;
		}
		return true;
	}
	return false;
}
	
void change_screen_mode(struct screen_mode_data *mode, bool redraw, bool resize_hud)
{
	// Get the screen mode here
	screen_mode = *mode;

	// "Redraw" change now and clear the screen
	if (redraw) {
		short w = std::max(mode->width, static_cast<short>(A1_MIN_GAME_WIDTH));
		short h = std::max(mode->height, static_cast<short>(A1_MIN_GAME_HEIGHT));
		if (!in_game && (mode->ui_scale_level == 0 || mode->acceleration == _no_acceleration))
		{
			w = menu_width();
			h = menu_height();
		}
		else
			get_auto_resolution_size(&w, &h, mode);
		change_screen_mode(w, h, mode->bit_depth, false, !in_game, resize_hud);
		clear_screen();
		recenter_mouse();
	}

	fps_counter.reset();
}

void change_screen_mode(short screentype)
{
	struct screen_mode_data *mode = &screen_mode;
	
	short w = std::max(mode->width, static_cast<short>(A1_MIN_GAME_WIDTH));
	short h = std::max(mode->height, static_cast<short>(A1_MIN_GAME_HEIGHT));
	if (screentype == _screentype_menu && (mode->ui_scale_level == 0 || mode->acceleration == _no_acceleration))
	{
		w = menu_width();
		h = menu_height();
	}
	else
		get_auto_resolution_size(&w, &h, mode);
	
	bool force_menu_size = (screentype == _screentype_menu || screentype == _screentype_chapter);
	change_screen_mode(w, h, mode->bit_depth, false, force_menu_size);
#ifdef A1_N64
	// cleared but not shown: whatever comes next draws over it at once (the
	// intro's picture fading out on the way to the menu flashed black first)
	clear_screen(false);
#else
	clear_screen();
#endif
	recenter_mouse();

	fps_counter.reset();
}

void toggle_fullscreen(bool fs)
{
	if (fs != screen_mode.fullscreen) {
		screen_mode.fullscreen = fs;
		if (in_game)
			change_screen_mode(&screen_mode, true);
		else {
		  change_screen_mode(&screen_mode, true);
		  clear_screen();
		}
	}
}

void toggle_fullscreen()
{
  toggle_fullscreen(! screen_mode.fullscreen);
  if (!in_game) {
    update_game_window();
  } 
}


/*
 *  Render game screen
 */

static bool clear_next_screen = false;
static void darken_world_window(void);

#ifdef A1_N64
#include "n64_infection.h"
#endif
void update_world_view_camera()
{
#ifdef A1_N64
	// Predator: whoever's out sees what somebody else does
	if (const short eye = n64_infection ? n64_infection_watched(current_player_index) : (short) NONE; eye != NONE)
	{
		const player_data *const p = get_player_data(eye);
		world_view->yaw = p->facing; world_view->pitch = p->elevation;
		world_view->maximum_depth_intensity = p->weapon_intensity;
		world_view->origin = p->camera_location; world_view->origin.z -= p->step_height;
		world_view->origin_polygon_index = p->camera_polygon_index;
		world_view->virtual_yaw = world_view->yaw * FIXED_ONE; world_view->virtual_pitch = world_view->pitch * FIXED_ONE;
		world_view->show_weapons_in_hand = true;	// (theirs: it's drawn as the current player's, n64_watching)
		return;
	}
#endif
	world_view->yaw = current_player->facing;
	world_view->pitch = current_player->elevation;
	world_view->maximum_depth_intensity = current_player->weapon_intensity;

	world_view->origin = current_player->camera_location;
	if (graphics_preferences->screen_mode.bobbing_type != BobbingType::camera_and_weapon)
		world_view->origin.z -= current_player->step_height;
	world_view->origin_polygon_index = current_player->camera_polygon_index;

	// Script-based camera control
	auto use_cameras = UseLuaCameras();

	world_view->virtual_yaw = world_view->yaw * FIXED_ONE;
#ifdef A1_N64
	{	// with the fraction the physics keeps (n64_fine_yaw.h)
		const _fixed d = current_player->variables.direction + current_player->variables.head_direction;
		world_view->virtual_yaw += d & (FIXED_ONE - 1);
	}
#endif
	world_view->virtual_pitch = world_view->pitch * FIXED_ONE;

	if (!use_cameras)
	{
		world_view->show_weapons_in_hand =
			!ChaseCam_GetPosition(world_view->origin,
								  world_view->origin_polygon_index,
								  world_view->yaw, world_view->pitch);

		if (current_player_index == local_player_index)
		{
			world_view->virtual_yaw += virtual_aim_delta().yaw;
			world_view->virtual_pitch += virtual_aim_delta().pitch;
		}
#ifdef A1_N64
		// The fraction the physics keeps and the turn's leftover can add up to a whole
		// step or more: that goes to the whole-step yaw. n64_fine_yaw_of took it for a
		// moved camera and left both out, a jump of up to a step (0.7 degrees) now and
		// then in a slow turn, once swimming had left a quarter step in the physics
		if (world_view->yaw == current_player->facing)	// (not the chase camera's)
		{
			const int32 v = (int32) world_view->virtual_yaw, whole = v >> FIXED_FRACTIONAL_BITS;
			world_view->yaw = NORMALIZE_ANGLE(whole);
			world_view->virtual_yaw = world_view->yaw * FIXED_ONE + (v & (FIXED_ONE - 1));
		}
#endif
	}
}

extern bool is_network_pregame;

#if defined(A1_N64) && defined(N64_RDP)
SDL_Surface *n64_main_surface() { return main_surface; }	// Rasterizer_N64.cpp draws into it
#endif
#ifdef A1_N64
#include "n64_prof.h"
void n64_release_term_buffer();
static bool n64_term_lent;	// 4 MB: Term_Buffer sits in the sprite cache (n64_ensure_term_buffer)
void n64_rdp_sync(), n64_view_sent();	// Rasterizer_N64.cpp
extern bool n64_terminal_hires;	// screen_drawing.cpp: terminals laid out for 640x480
extern "C" int sdl_n64_terminal_unreserve(void);
extern "C" int sdl_n64_terminal_redraw(void);	// sdl2-n64: the 640x480 screen terminals use
extern "C" int sdl_n64_present_terminal(SDL_Surface *page, int w, int h, const uint8_t *pict, const uint16_t *pict_pal, int px, int py, int pw, int ph, int ppitch);
extern const uint8 *n64_term_pict;	// computer_interface.cpp: the page's picture
extern int n64_term_pict_x, n64_term_pict_y, n64_term_pict_w, n64_term_pict_h, n64_term_pict_pitch;
extern uint16 n64_term_pict_pal[256];
extern "C" int sdl_n64_map_open, sdl_n64_terminal_open;	// sdl2-n64: D-pad up/down zoom the map while it's open
#endif
int n64_view_yoff = 0, n64_view_h = 0;	// Rasterizer_N64: the rows of the screen a view is drawn into (0: all)
int n64_view_xoff = 0, n64_view_w = 0;	// ...and its columns (0: all of them)
extern "C" { int n64_split_active = 0; }	// sdl2-n64: the screen is split this frame (a status display per half)
// Co-op split screen: player 1's view in the top half, player 2's in the
// bottom, each the full width (so as wide an angle as one player gets) and
// half the height. Each view is a copy of world_view, set up for its player.
short n64_player_submerged_fade(short player_index);	// player.cpp
void n64_fade_for_view(short effect, short player);	// fades.cpp
void n64_fade_restore();
// A player's map, in their own view: x, y, w, h on the screen (RDP-drawn,
// as render_overhead_map's; the names on it drawn on top)
void n64_update_automap(struct view_data *view);	// render.cpp
static bool n64_hold_update;	// the map's texts are being drawn: each would put the unfinished picture on the screen
static void n64_render_view_map(view_data *view, int x, int y, int w, int h, short over = NONE)	// over: the player whose view is under it, only the map's lines on it
{
	extern int n64_map_lines_only;	// OverheadMap_SDL.cpp
	if (over == NONE) n64_update_automap(view);	// (what this player sees joins the map: a view does that itself)
	else {	// (another colour under a green liquid: as render_overhead_map)
		const short under = n64_player_submerged_fade(over);
		n64_map_lines_only = under == _effect_under_sewage || under == _effect_under_goo || under == _effect_under_jjaro ? 2 : 1;
	}
	extern bool n64_map_rdp;
	void n64_map_begin(int x, int y, int w, int h);
	void n64_map_end();
	void n64_map_draw_texts(SDL_Surface *s, int x0, int y0);
	struct overhead_map_data od;
	od.half_width = w >> 1; od.half_height = h >> 1;
	od.width = w; od.height = h;
	od.top = od.left = 0;
	od.scale = view->overhead_map_scale;
	od.mode = _rendering_game_map;
	od.origin.x = view->origin.x; od.origin.y = view->origin.y;
	n64_map_begin(x, y, w, h);
	n64_map_rdp = true;
	_render_overhead_map(&od);
	n64_map_rdp = false;
	n64_map_end();
	n64_hold_update = true;	// (render_screen shows it once every view is done)
	n64_map_draw_texts(main_surface, x & ~3, y);
	n64_hold_update = false;
	n64_map_lines_only = 0;
}
extern "C" int n64_player_map_open(int player)	// sdl2-n64: no motion sensor over a player's map
{
	return dynamic_world && player >= 0 && player < dynamic_world->player_count && PLAYER_HAS_MAP_OPEN(get_player_data(player));
}
extern "C" int n64_player_map_full(int player) { return n64_player_map_open(player) && !(n64_map_see_through >> player & 1); }	// (not the see-through one)
// a view, and Mirror Mode's turn of it (with a map open, n64_map_end has done it). Apart from
// render_screen: that's busy code, laid out by size (tools/code_layout.py)
__attribute__((noinline)) static void n64_render_view(view_data *view, bitmap_definition *dest)
{
	render_view(view, dest);
	if (!view->terminal_mode_active && !view->overhead_map_active) n64_mirror_view(n64_view_xoff, n64_view_yoff, n64_view_w, n64_view_h);
}
// Predator: a view of someone who's out is drawn as the one they watch, so the gun in hand is theirs
struct n64_watching {
	const short me = current_player_index;
	explicit n64_watching(short eye) { if (eye != NONE) set_current_player_index(eye); }
	~n64_watching() { if (current_player_index != me) set_current_player_index(me); }
};
static void n64_render_split(bitmap_definition *dest)
{
	// 2 players: top and bottom halves; 3 or 4 (versus): quarters, player 1
	// top left, 2 top right, 3 bottom left, 4 bottom right (with 3, that
	// corner has the scores: sdl2-n64)
	view_data *const full = world_view;
	const short saved_current = current_player_index;
	const int n = std::min<int>(n64_view_count(), 4);
	const bool quarters = n >= 3;
	static view_data v[4];
	for (short i = 0; i < n; i++)
	{
		v[i] = *full;
		if (i) v[i].overhead_map_scale = n64_map_scale[i] ? n64_map_scale[i] : DEFAULT_OVERHEAD_MAP_SCALE;	// (their own zoom)
		// this player's own teleport stretch and extravision
		const float wide = get_player_data(i)->extravision_duration ? EXTRAVISION_FIELD_OF_VIEW
			: full->target_field_of_view == EXTRAVISION_FIELD_OF_VIEW || full->target_field_of_view == NORMAL_FIELD_OF_VIEW
			? (n == 2 ? 100.f : NORMAL_FIELD_OF_VIEW)	// (two players' halves are wide and low: 80 across would leave 35 up and down, this 48)
			: full->target_field_of_view;
		const short eye = n64_infection_watched(i), seer = eye != NONE ? eye : i;	// (Predator, out: another's eyes)
		v[i].shading_mode = get_player_data(seer)->infravision_duration ? _shading_infravision : _shading_normal;	// (Hypervision: theirs alone; player 1's was everyone's)
		v[i].target_field_of_view = wide;
		v[i].field_of_view = n64_view_fx[i].fov ? n64_view_fx[i].fov : wide;
		v[i].effect = n64_view_fx[i].effect;
		v[i].effect_phase = n64_view_fx[i].phase;
		v[i].screen_height = full->screen_height / 2;
		if (quarters)
		{	// half as wide, and its standard width too: the same horizontal angle
			v[i].screen_width = full->screen_width / 2;
			v[i].standard_screen_width = full->standard_screen_width / 2;
		}
		initialize_view_data(&v[i]);	// (2 players: same width and standard width: the same horizontal angle)
		world_view = &v[i];
		set_current_player_index(i);
		update_world_view_camera();
		v[i].landscape_yaw = v[i].yaw - v[i].half_cone;	// the sky follows this player's facing (initialize_view_data took the old yaw)
		n64_view_xoff = quarters ? (i % 2) * v[i].screen_width : 0;
		n64_view_yoff = (quarters ? i / 2 : i) * v[i].screen_height;
		n64_view_w = quarters ? v[i].screen_width : 0;
		n64_view_h = v[i].screen_height;
		n64_watching as(eye);
		n64_fade_for_view(n64_player_submerged_fade(seer), i);	// this player's own underwater colour (and flashes)
		if (PLAYER_HAS_MAP_OPEN(get_player_data(i)) && View_MapActive())	// their map, in their view only
		{
			const bool over = n64_map_see_through >> i & 1;	// (the user's wish: over the game here too)
			if (over) render_view(&v[i], dest);	// (Mirror Mode: n64_map_end turns both)
			n64_render_view_map(&v[i], n64_view_xoff, n64_view_yoff, quarters ? v[i].screen_width : full->screen_width, v[i].screen_height, over ? i : (short) NONE);
			if (!over) v[i].effect = NONE;	// (only a view moves it on: it would play once the map's closed)
		}
		else
			n64_render_view(&v[i], dest);
		n64_view_fx[i] = { v[i].effect, v[i].effect_phase, v[i].field_of_view };	// (rendering moved them on)
	}
	n64_fade_restore();
	n64_view_xoff = n64_view_w = n64_view_yoff = n64_view_h = 0;
	world_view = full;
	set_current_player_index(saved_current);
	// what rendering changes over time (field of view), from player 1's view; the effects are in n64_view_fx
	full->field_of_view = v[0].field_of_view;
	full->effect = NONE;
}
extern "C" { uint32_t n64_view_us, n64_prev_us, n64_post_us; uint64_t get_ticks_us(void); }	// debug overlay: render_view's total, render_screen before and after it
extern "C" { uint32_t n64_post_part[8]; }	// debug overlay: the post-view part by step (0 sync + crosshairs, 1 text, 2 HUD/terminal, 3 the present)
static uint32_t n64_pm_t;
#define N64_POSTMARK(k) do { const uint32_t n64_pm_now = (uint32_t) get_ticks_us(); n64_post_part[k] += n64_pm_now - n64_pm_t; n64_pm_t = n64_pm_now; } while (0)
struct N64PostTimer { uint32_t t0 = 0; ~N64PostTimer() { if (t0) { N64_POSTMARK(3); n64_post_us += (uint32_t) get_ticks_us() - t0; } } };
void render_screen(short ticks_elapsed)
{
#ifdef A1_N64
	n64_prof_frame();	// the fine-grained timers on or off for this frame (the overlay's level)
	N64ProfScope n64_prof_(N64_PROF_RENDER);
	const uint32_t n64_rs0 = (uint32_t) get_ticks_us();
	N64PostTimer n64_post_;
	// (split screen: each player's map is in their own view; this is player 1's, for controller 1)
	sdl_n64_map_open = n64_view_count() > 1 ? PLAYER_HAS_MAP_OPEN(get_player_data(0)) : world_view->overhead_map_active;
	n64_map_over_view = sdl_n64_map_open && (n64_map_see_through & 1);
	sdl_n64_terminal_open = player_in_terminal_mode(local_player_index);	// controller 1's input: its own terminal only
	if (n64_view_count() > 1)
	{	// another player reading a terminal (co-op): shown full screen, as
		// player 1's is; player 1's own terminal comes first
		short shown = local_player_index;
		if (!player_in_terminal_mode(local_player_index))
			for (short p = 0; p < dynamic_world->player_count; p++)
				if (player_in_terminal_mode(p)) { shown = p; break; }
		if (shown != current_player_index) { set_current_player_index(shown); dirty_terminal_view(shown); }
	}
#endif
	// Make whatever changes are necessary to the world_view structure based on whichever player is frontmost
	world_view->ticks_elapsed = ticks_elapsed;
	world_view->tick_count = dynamic_world->tick_count;
#ifdef A1_N64
	const short n64_eye = n64_infection_watched(current_player_index);	// (Predator, out: another's eyes)
	if (n64_eye != NONE && get_player_data(n64_eye)->infravision_duration) world_view->shading_mode = _shading_infravision;
	else if (n64_eye != NONE) world_view->shading_mode = _shading_normal;
	else
#endif
	world_view->shading_mode = current_player->infravision_duration ? _shading_infravision : _shading_normal;

	update_world_view_camera();

	auto heartbeat_fraction = get_heartbeat_fraction();
	world_view->heartbeat_fraction = heartbeat_fraction;
	update_interpolated_world(heartbeat_fraction);

	bool SwitchedModes = false;
	
	// Suppress the overhead map if desired
#ifdef A1_N64	// split screen: the map goes in that player's own view (n64_render_split), not over the screen
	if (PLAYER_HAS_MAP_OPEN(current_player) && View_MapActive() && n64_view_count() <= 1) {
#else
	if (PLAYER_HAS_MAP_OPEN(current_player) && View_MapActive()) {
#endif
		if (!world_view->overhead_map_active) {
			set_overhead_map_status(true);
			SwitchedModes = true;
		}
	} else {
		if (world_view->overhead_map_active) {
			set_overhead_map_status(false);
			SwitchedModes = true;
		}
	}

	if(player_in_terminal_mode(current_player_index)) {
		if (!world_view->terminal_mode_active) {
			set_terminal_status(true);
			SwitchedModes = true;
		}
	} else {
		if (world_view->terminal_mode_active) {
			set_terminal_status(false);
			SwitchedModes = true;
		}
	}
#ifdef A1_N64
	// a 640x480 terminal: drawn again when its screen has gone (the pause menu is
	// 320x240) or, paused, has to go (it's then shrunk behind the pause menu)
	if (n64_terminal_hires && world_view->terminal_mode_active && sdl_n64_terminal_redraw())
		dirty_terminal_view(current_player_index);
	if (n64_low_ram && n64_term_lent && !world_view->terminal_mode_active)
		n64_release_term_buffer();	// 4 MB: the sprite cache back before this frame's view (the weapon in hand drew a frame late)
#endif

	// Set rendering-window bounds for the current sort of display to render
	screen_mode_data *mode = &screen_mode;

	SDL_Rect HUD_DestRect = Screen::instance()->hud_rect();
	SDL_Rect ViewRect, MapRect, TermRect;

	bool ViewChangedSize = false;
	bool MapChangedSize = false;
#ifdef A1_N64
	if (n64_view_gone) ViewChangedSize = MapChangedSize = true;	// (made again for the first game after n64_view_forget)
	n64_view_gone = false;
#endif

	// Switching fullscreen mode requires much the same reinitialization as switching the screen size
	if (mode->fullscreen != PrevFullscreen) {
		PrevFullscreen = mode->fullscreen;
		ViewChangedSize = true;
		MapChangedSize = true;
	}

	// Each kind of display needs its own size
	ViewRect = Screen::instance()->view_rect();
	MapRect = Screen::instance()->map_rect();
	TermRect = Screen::instance()->term_rect();
	
	static SDL_Rect PrevViewRect = { 0, 0, 0, 0 };
	if (memcmp(&PrevViewRect, &ViewRect, sizeof(SDL_Rect)))
	{
		ViewChangedSize = true;
		PrevViewRect = ViewRect;
	}

	static SDL_Rect PrevMapRect = { 0, 0, 0, 0 };
	if (memcmp(&PrevMapRect, &MapRect, sizeof(SDL_Rect)))
	{
		MapChangedSize = true;
		PrevMapRect = MapRect;
	}
	
	static bool PrevTransparent = false;
	bool MapIsTranslucent = map_is_translucent();
	if (PrevTransparent != MapIsTranslucent)
	{
		MapChangedSize = true;
		PrevTransparent = MapIsTranslucent;
	}
	
	static bool PrevHighRes = true;
	bool HighResolution = mode->high_resolution || is_network_pregame;
	if (PrevHighRes != HighResolution)
	{
		ViewChangedSize = true;
		PrevHighRes = HighResolution;
	}
	
	static short PrevDepth = 0;
	if (PrevDepth != mode->bit_depth)
	{
		ViewChangedSize = true;
		PrevDepth = mode->bit_depth;
	}

	static bool PrevDrawEveryOtherLine = false;
	bool DrawEveryOtherLine = mode->draw_every_other_line;
	if (PrevDrawEveryOtherLine != DrawEveryOtherLine) {
		ViewChangedSize = true;
		PrevDrawEveryOtherLine = DrawEveryOtherLine;
	}

	SDL_Rect BufferRect = {0, 0, ViewRect.w, ViewRect.h};
	// Now the buffer rectangle; be sure to shrink it as appropriate
	if (!HighResolution && screen_mode.acceleration == _no_acceleration) {
		BufferRect.w >>= 1;
		BufferRect.h >>= 1;
	}

	// Set up view data appropriately
	world_view->screen_width = BufferRect.w;
	world_view->screen_height = BufferRect.h;
	world_view->standard_screen_width = 2 * BufferRect.h;
	initialize_view_data(world_view);

	bool update_full_screen = false;
	if (ViewChangedSize || MapChangedSize || SwitchedModes) {
		clear_screen_margin();
		if (!OGL_IsActive() && DrawEveryOtherLine)
			clear_screen();
		update_full_screen = true;
		if (Screen::instance()->hud() && !Screen::instance()->lua_hud() && !is_network_pregame)
			draw_interface();

		// Reallocate the drawing buffer
		if (ViewChangedSize)
			reallocate_world_pixels(BufferRect.w, BufferRect.h);
		if (MapChangedSize)
			reallocate_map_pixels(MapRect.w, MapRect.h);

		dirty_terminal_view(current_player_index);
	} 
	else if (screen_mode.acceleration != _no_acceleration && clear_next_screen)
	{
		clear_screen(false);
		update_full_screen = true;
		if (Screen::instance()->hud() && !Screen::instance()->lua_hud() && !is_network_pregame)
			draw_interface();

		clear_next_screen = false;
	}

	interpolate_world_view(heartbeat_fraction);

#ifdef HAVE_OPENGL
	// Is map to be drawn with OpenGL?
	if (OGL_IsActive() && world_view->overhead_map_active)
		OGL_MapActive = true;
	else
		OGL_MapActive = false;

	// Set OpenGL viewport to world view
	Rect sr = MakeRect(0, 0, Screen::instance()->height(), Screen::instance()->width());
	Rect vr = MakeRect(ViewRect);
	Screen::instance()->bound_screen_to_rect(ViewRect);
	OGL_SetWindow(sr, vr, true);
	
#endif

    // clear drawing from previous frame
    // (GL must do this before render_view)
    if (screen_mode.acceleration != _no_acceleration)
        clear_screen_margin();
    
	// Update software_render_dest
	if (OGL_IsActive())
		software_render_dest.clear();
	else if (software_render_dest.empty() || ViewChangedSize)
		software_render_dest = bitmap_definition_of_sdl_surface(world_pixels);
	
	// Render world view
#ifdef A1_N64
	const uint32_t n64_rv0 = (uint32_t) get_ticks_us();
	n64_prev_us += n64_rv0 - n64_rs0;
#endif
#ifdef A1_N64
	n64_split_active = n64_view_count() > 1 && !world_view->terminal_mode_active;	// (maps: in each player's view)
	if (n64_split_active)
		n64_render_split(software_render_dest.get());
	else
	{ n64_watching as(n64_eye); n64_render_view(world_view, software_render_dest.get()); }
#else
	render_view(world_view, software_render_dest.get());
#endif
#ifdef A1_N64
	n64_view_sent();	// (the RDP goes on with the view; what the CPU draws on it next waits for it)
	n64_post_.t0 = (uint32_t) get_ticks_us();
	n64_pm_t = n64_post_.t0;
	n64_view_us += n64_post_.t0 - n64_rv0;
#endif

    // clear Lua drawing from previous frame
    // (SDL is slower if we do this before render_view)
    if (screen_mode.acceleration == _no_acceleration &&
		(MapIsTranslucent || Screen::instance()->lua_hud()))
        clear_screen_margin();

	if (game_is_networked && is_network_pregame)
	{
		clear_screen(false);

#ifdef HAVE_OPENGL
		if (OGL_IsActive())
		{
			Screen::instance()->bound_screen();
			OGL_SetWindow(sr, sr, true);
			DisplayNetLoadingScreen(MainScreenSurface());
			OGL_SwapBuffers();
			return;
		}
#endif
		SDL_Rect rect = { (Screen::instance()->window_rect().w - ViewRect.w) / 2, (Screen::instance()->window_rect().h - ViewRect.h) / 2, 0, 0 };
		SDL_FillRect(world_pixels, NULL, SDL_MapRGB(world_pixels->format, 0, 0, 0));
		DisplayNetLoadingScreen(world_pixels);
		update_screen(rect, rect, true, false);
		MainScreenUpdateRect(0, 0, 0, 0);
		return;
	}
    
	// Render crosshairs
#ifdef A1_N64
	if ((!world_view->overhead_map_active || map_is_translucent()) && !world_view->terminal_mode_active)
#else
	if (!world_view->overhead_map_active && !world_view->terminal_mode_active)
#endif
	  if (NetAllowCrosshair())
	    if (Crosshairs_IsActive())
#ifdef HAVE_OPENGL
			if (!OGL_RenderCrosshairs())
#endif
#if defined(A1_N64) && defined(N64_RDP)
				{ n64_rdp_sync(); Crosshairs_Render(main_surface); }	// the view is drawn straight into main_surface
#else
				Crosshairs_Render(world_pixels);
#endif

#if defined(A1_N64) && defined(N64_RDP)
	SDL_Surface *disp_pixels = main_surface;
#else
	SDL_Surface *disp_pixels = world_pixels;
#endif
#if !(defined(A1_N64) && defined(N64_RDP))	// RDP: the map is drawn straight onto the screen
	if (world_view->overhead_map_active) {
#ifdef A1_N64
		n64_ensure_map_buffer();
#endif
		disp_pixels = Map_Buffer;
	}
#endif
	
#ifdef A1_N64
	if (n64_post_.t0) N64_POSTMARK(0);
#endif
	// Display FPS and position
	if (!world_view->terminal_mode_active) {
	  extern bool chat_input_mode;
	  if (!chat_input_mode){
		update_fps_display(disp_pixels);
	  }
	  DisplayPosition(disp_pixels);
	  DisplayScores(disp_pixels);
	}
	DisplayMessages(disp_pixels);
	DisplayInputLine(disp_pixels);
#ifdef A1_N64
	if (n64_post_.t0) N64_POSTMARK(1);
#endif
	
#ifdef HAVE_OPENGL
	// Set OpenGL viewport to whole window (so HUD will be in the right position)
	Screen::instance()->bound_screen();
	OGL_SetWindow(sr, sr, true);
#endif
	

	// If the main view is not being rendered in software but OpenGL is active,
	// then blit the software rendering to the screen
	if (screen_mode.acceleration != _no_acceleration) {
#ifdef HAVE_OPENGL
		if (Screen::instance()->hud()) {
			if (Screen::instance()->lua_hud())
				Lua_DrawHUD(ticks_elapsed);
			else {
				Rect dr = MakeRect(HUD_DestRect);
				OGL_DrawHUD(dr, ticks_elapsed);
			}
		}
		
		if (world_view->terminal_mode_active) {
			// Copy 2D rendering to screen

			if (Term_RenderRequest) {
				SDL_SetSurfaceBlendMode(Term_Buffer, SDL_BLENDMODE_NONE);
				Term_Blitter.Load(*Term_Buffer);
				Term_RenderRequest = false;
			}
			Term_Blitter.nearFilter = TxtrTypeInfoList[OGL_Txtr_HUD].NearFilter;
			Term_Blitter.Draw(TermRect);
		}

#endif
	} else {
		// Update world window
#if !(defined(A1_N64) && defined(N64_RDP))	// RDP: the view is already in main_surface
		if (!world_view->terminal_mode_active &&
			(!world_view->overhead_map_active || MapIsTranslucent))
			update_screen(BufferRect, ViewRect, HighResolution, DrawEveryOtherLine);
#endif
		
		// Update map
#if !(defined(A1_N64) && defined(N64_RDP))
		if (world_view->overhead_map_active) {
#ifdef A1_N64
			n64_ensure_map_buffer();
#endif
			SDL_Rect src_rect = { 0, 0, MapRect.w, MapRect.h };
			DrawSurface(Map_Buffer, MapRect, src_rect);
		}
#endif
		
		// Update HUD
		if (Screen::instance()->lua_hud())
		{
			Lua_DrawHUD(ticks_elapsed);
		}
		else if (HUD_RenderRequest) {
			SDL_Rect src_rect = { 0, 320, 640, 160 };
			DrawSurface(HUD_Buffer, HUD_DestRect, src_rect);
			HUD_RenderRequest = false;
		}

		// Update terminal
#ifdef A1_N64
		if (!world_view->terminal_mode_active && Term_Buffer && Screen::instance()->hud())
			n64_release_term_buffer();
		if (!world_view->terminal_mode_active && !Screen::instance()->hud())
			n64_release_term_buffer();	// marks the palette for a refresh
		if (world_view->terminal_mode_active && Term_Buffer) {
#else
		if (world_view->terminal_mode_active) {
#endif
			if (Term_RenderRequest || Screen::instance()->lua_hud()) {
				SDL_Rect src_rect = { 0, 0, Term_Buffer->w, Term_Buffer->h };
#ifdef A1_N64
				{	// only the terminal's own area (the buffer has extra rows for the map)
					screen_rectangle *tr = get_interface_rectangle(_terminal_screen_rect);
					src_rect.w = RECTANGLE_WIDTH(tr); src_rect.h = RECTANGLE_HEIGHT(tr);
				}
				// The terminal fills the screen inside an 8-pixel black border
				// (kept clear of the edges TVs crop). It's laid out at that size
				// (screen_drawing.cpp), so it's copied pixel for pixel; anything
				// else is shrunk by averaging pixels.
				// (8 MB: on a 640x480 screen of its own, if there's memory: the RDP
				// draws it straight there, and main_surface keeps the last view)
				if (n64_terminal_hires && sdl_n64_present_terminal(Term_Buffer, src_rect.w, src_rect.h,
						n64_term_pict, n64_term_pict_pal, n64_term_pict_x, n64_term_pict_y, n64_term_pict_w, n64_term_pict_h, n64_term_pict_pitch))
					update_full_screen = false;	// (shown already: showing main_surface below would close that screen again)
				else {
				const int border = 8;
				SDL_Rect full = { 0, 0, main_surface->w, main_surface->h };
				SDL_Rect inner = { border, border, main_surface->w - 2 * border, main_surface->h - 2 * border };
				SDL_FillRect(main_surface, &full, SDL_MapRGB(main_surface->format, 0, 0, 0));
				if (src_rect.w == inner.w && src_rect.h == inner.h)
					SDL_BlitSurface(Term_Buffer, &src_rect, main_surface, &inner);
				else
					sdl_n64_blit_smooth(Term_Buffer, &src_rect, main_surface, &inner);
				MainScreenUpdateRects(1, &full);
				}
				if (false)
#endif
				DrawSurface(Term_Buffer, TermRect, src_rect);
				Term_RenderRequest = false;
			}
		}

		if (!get_keyboard_controller_status())
		{
			darken_world_window();
		}

#ifdef A1_N64
		if (n64_post_.t0) N64_POSTMARK(2);
#endif
		if (update_full_screen || Screen::instance()->lua_hud())
		{
			MainScreenUpdateRect(0, 0, 0, 0);
		}
		else if ((!world_view->overhead_map_active || MapIsTranslucent) &&
				 !world_view->terminal_mode_active)
		{
			MainScreenUpdateRects(1, &ViewRect);
		}
	}

#ifdef HAVE_OPENGL
	// Swap OpenGL double-buffers
	if (screen_mode.acceleration != _no_acceleration)
	{
		if (!get_keyboard_controller_status())
		{
			darken_world_window();
		}

		OGL_SwapBuffers();
	}
#endif
	
	Movie::instance()->AddFrame(Movie::FRAME_NORMAL);
}

/*
 *  Blit world view to screen
 */

template <class T>
static inline void quadruple_surface(
	const T *src,
	int src_pitch,
	T *dst, int dst_pitch,
	const SDL_Rect &dst_rect,
	bool every_other_line)
{
	int width = dst_rect.w / 2;
	int height = dst_rect.h / 2;
	dst += dst_rect.y * dst_pitch / sizeof(T) + dst_rect.x;
	T *dst2 = dst + dst_pitch / sizeof(T);

	uint32 black_pixel = SDL_MapRGB(main_surface->format, 0, 0, 0);
	bool overlay_active = world_view->overhead_map_active
		&& map_is_translucent();
	
	while (height-- > 0) {
		if (every_other_line) {
			if (overlay_active) {
				// overlay map needs us to clear all the scanlines, so we have
				// to put black in the "skipped" lines
				for (int x=0; x<width; x++) {
					dst[x * 2] = dst[x * 2 + 1] = src[x];
					dst2[x * 2] = dst2[x * 2 + 1] = black_pixel;
				}
			} else {
				for (int x=0; x<width; x++) {
					dst[x * 2] = dst[x * 2 + 1] = src[x];
				}
			}
		} else {
			for (int x=0; x<width; x++) {
				T p = src[x];
				dst[x * 2] = dst[x * 2 + 1] = p;
				dst2[x * 2] = dst2[x * 2 + 1] = p;
			}
		}

		src += src_pitch / sizeof(T);
		dst += dst_pitch * 2 / sizeof(T);
		dst2 += dst_pitch * 2 / sizeof(T);
	}
}

static void apply_gamma(SDL_Surface *src, SDL_Surface *dst)
{
	if (SDL_MUSTLOCK(dst)) {
	    if (SDL_LockSurface(dst) < 0) return;
	}
	uint32 px, dst_px;
	uint8 src_r, src_g, src_b;
	uint8 dst_r, dst_g, dst_b;
	
	uint32 srm = src->format->Rmask, sgm = src->format->Gmask, sbm = src->format->Bmask;
	uint32 drm = dst->format->Rmask, dgm = dst->format->Gmask, dbm = dst->format->Bmask;
	uint32 srs = src->format->Rshift, sgs = src->format->Gshift, sbs = src->format->Bshift;
	uint32 drs = dst->format->Rshift, dgs = dst->format->Gshift, dbs = dst->format->Bshift;
	uint32 srl = src->format->Rloss, sgl = src->format->Gloss, sbl = src->format->Bloss;
	uint32 drl = dst->format->Rloss, dgl = dst->format->Gloss, dbl = dst->format->Bloss;
	
	int sbpp = src->format->BytesPerPixel;
	int dbpp = dst->format->BytesPerPixel;
	uint8 *sptr = static_cast<uint8*>(src->pixels);
	uint8 *dptr = static_cast<uint8*>(dst->pixels);
	size_t numpixels = src->w * src->h;
	for (size_t i = 0; i < numpixels; ++i) {
		switch (sbpp) {
			case 2:
				px = reinterpret_cast<uint16*>(sptr)[i];
				break;
			case 4:
				px = reinterpret_cast<uint32*>(sptr)[i];
				break;
			default:
				return;
		}
	
		src_r = ((px & srm) >> srs) << srl;
		src_g = ((px & sgm) >> sgs) << sgl;
		src_b = ((px & sbm) >> sbs) << sbl;
		dst_r = current_gamma_r[src_r] >> 8;
		dst_g = current_gamma_g[src_g] >> 8;
		dst_b = current_gamma_b[src_b] >> 8;
		dst_px = (((dst_r >> drl) << drs) & drm) |
				 (((dst_g >> dgl) << dgs) & dgm) |
				 (((dst_b >> dbl) << dbs) & dbm);
			
		switch (dbpp) {
			case 2:
				reinterpret_cast<uint16*>(dptr)[i] = dst_px;
				break;
			case 4:
				reinterpret_cast<uint32*>(dptr)[i] = dst_px;
				break;
			default:
				return;
		}
	}
	if (SDL_MUSTLOCK(dst))
		SDL_UnlockSurface(dst);
}

static inline bool pixel_formats_equal(SDL_PixelFormat* a, SDL_PixelFormat* b)
{
	return (a->BytesPerPixel == b->BytesPerPixel &&
		a->Rmask == b->Rmask &&
		a->Gmask == b->Gmask &&
		a->Bmask == b->Bmask);
}

static void update_screen(SDL_Rect &source, SDL_Rect &destination, bool hi_rez, bool every_other_line)
{
	SDL_Surface *s = world_pixels;
	if (!using_default_gamma && bit_depth > 8) {
		apply_gamma(world_pixels, world_pixels_corrected);
		s = world_pixels_corrected;
	}
		
	if (hi_rez) 
	{
		SDL_BlitSurface(s, NULL, main_surface, &destination);
	} 
	else 
	{
#ifdef A1_N64
		// half-resolution view: scale the 8-bit buffer straight onto the
		// screen (no per-frame converted copy)
		SDL_BlitScaled(s, NULL, main_surface, &destination);
		return;
#endif
		SDL_Surface* intermediary = 0;
		if (SDL_MUSTLOCK(main_surface)) 
		{
			if (SDL_LockSurface(main_surface) < 0) return;
		}

		if (!pixel_formats_equal(s->format, main_surface->format))
		{
			intermediary = SDL_ConvertSurface(s, main_surface->format, s->flags);
			s = intermediary;
		}

		switch (s->format->BytesPerPixel) 
		{
		case 1:
			quadruple_surface((pixel8 *)s->pixels, s->pitch, (pixel8 *)main_surface->pixels, main_surface->pitch, destination, every_other_line);
			break;
		case 2:
			quadruple_surface((pixel16 *)s->pixels, s->pitch, (pixel16 *)main_surface->pixels, main_surface->pitch, destination, every_other_line);
			break;
		case 4:
			quadruple_surface((pixel32 *)s->pixels, s->pitch, (pixel32 *)main_surface->pixels, main_surface->pitch, destination, every_other_line);
			break;
		}
		
		if (SDL_MUSTLOCK(main_surface)) {
			SDL_UnlockSurface(main_surface);
		}

		if (intermediary) 
		{
			SDL_FreeSurface(intermediary);
		}
	}
//	SDL_UpdateRects(main_surface, 1, &destination);
}


/*
 *  Update game display if it was overdrawn
 */

void update_screen_window(void)
{
	draw_interface();
	assert_world_color_table(interface_color_table, world_color_table);
}


/*
 *  Color table handling
 */

static void build_sdl_color_table(const color_table *color_table, SDL_Color *colors)
{
	const rgb_color *src = color_table->colors;
	SDL_Color *dst = colors;
	for (int i=0; i<color_table->color_count; i++) {
		dst->r = src->red >> 8;
		dst->g = src->green >> 8;
		dst->b = src->blue >> 8;
		dst->a = 0xff;
		src++; dst++;
	}
}

void initialize_gamma(void)
{
	if (!default_gamma_inited) {
		default_gamma_inited = true;
		for (int i = 0; i < 256; ++i) {
			default_gamma_r[i] = default_gamma_g[i] = default_gamma_b[i] = i << 8;
		}
		memcpy(current_gamma_r, default_gamma_r, sizeof(current_gamma_r));
		memcpy(current_gamma_g, default_gamma_g, sizeof(current_gamma_g));
		memcpy(current_gamma_b, default_gamma_b, sizeof(current_gamma_b));
	}
}

void build_direct_color_table(struct color_table *color_table, short bit_depth)
{
	if (!shell_options.nogamma && !default_gamma_inited)
		initialize_gamma();
	color_table->color_count = 256;
	rgb_color *color = color_table->colors;
	bool force_software = Movie::instance()->IsRecording();
	for (int i=0; i<256; i++, color++)
	{
		color->red = force_software ? i << 8 : default_gamma_r[i];
		color->green = force_software ? i << 8 : default_gamma_g[i];
		color->blue = force_software ? i << 8 : default_gamma_b[i];
	}
}

void change_interface_clut(struct color_table *color_table)
{
	memcpy(interface_color_table, color_table, sizeof(struct color_table));
}

void change_screen_clut(struct color_table *color_table)
{
	if (bit_depth == 8) {
		memcpy(uncorrected_color_table, color_table, sizeof(struct color_table));
		memcpy(interface_color_table, color_table, sizeof(struct color_table));
	} else {
		build_direct_color_table(uncorrected_color_table, bit_depth);
		memcpy(interface_color_table, uncorrected_color_table, sizeof(struct color_table));
	}

	gamma_correct_color_table(uncorrected_color_table, world_color_table, screen_mode.gamma_level);
	memcpy(visible_color_table, world_color_table, sizeof(struct color_table));

	assert_world_color_table(interface_color_table, world_color_table);
}

#if defined(A1_N64) && defined(N64_RDP)
int n64_screen_clut_count = 0;	// colours in current_gamma_*: the palette the RDP renderer uses
#endif
#ifdef A1_N64
void n64_fade_shown();	// fades.cpp
#endif
void animate_screen_clut(struct color_table *color_table, bool full_screen)
{
#ifdef A1_N64
	n64_fade_shown();
#endif
#if defined(A1_N64) && defined(N64_RDP)
	n64_screen_clut_count = color_table->color_count;
#endif
	for (int i=0; i<color_table->color_count; i++) {
		current_gamma_r[i] = color_table->colors[i].red;
		current_gamma_g[i] = color_table->colors[i].green;
		current_gamma_b[i] = color_table->colors[i].blue;
	}
	using_default_gamma = !memcmp(color_table, uncorrected_color_table, sizeof(struct color_table));
	
	if (interface_bit_depth == 8) {
		SDL_Color colors[256];
		build_sdl_color_table(color_table, colors);
		if (world_pixels)
			SDL_SetPaletteColors(world_pixels->format->palette, colors, 0, 256);
		if (HUD_Buffer)
			SDL_SetPaletteColors(HUD_Buffer->format->palette, colors, 0, 256);
	}
}

void assert_world_color_table(struct color_table *interface_color_table, struct color_table *world_color_table)
{
	if (interface_bit_depth == 8) {
		SDL_Color colors[256];
		build_sdl_color_table(interface_color_table, colors);
		if (world_pixels)
			SDL_SetPaletteColors(world_pixels->format->palette, colors, 0, 256);
		if (HUD_Buffer)
			SDL_SetPaletteColors(HUD_Buffer->format->palette, colors, 0, 256);
	}
	if (world_color_table)
		animate_screen_clut(world_color_table, false);
}


/*
 *  Render terminal
 */

void render_computer_interface(struct view_data *view)
{
	_set_port_to_term();
	_render_computer_interface();
	_restore_port();
}


/*
 *  Render overhead map
 */

void render_overhead_map(struct view_data *view)
{
#ifdef HAVE_OPENGL
	if (OGL_IsActive()) {
		// Set OpenGL viewport to world view
		Rect sr = MakeRect(0, 0, Screen::instance()->height(), Screen::instance()->width());
		SDL_Rect MapRect = Screen::instance()->map_rect();
		Rect mr = MakeRect(MapRect);
		Screen::instance()->bound_screen_to_rect(MapRect);
		OGL_SetWindow(sr, mr, true);
	}
#endif
	struct overhead_map_data overhead_data;
#if defined(A1_N64) && defined(N64_RDP)
	// the RDP draws it straight onto the screen (Rasterizer_N64.cpp): no map
	// buffer, nothing drawn pixel by pixel, nothing copied
	{
		extern bool n64_map_rdp;
		void n64_map_begin(int x, int y, int w, int h);
		void n64_map_end();
		void n64_map_draw_texts(SDL_Surface *s, int x0, int y0);
		SDL_Rect mr = Screen::instance()->map_rect();
		overhead_data.half_width = mr.w >> 1;
		overhead_data.half_height = mr.h >> 1;
		overhead_data.width = mr.w;
		overhead_data.height = mr.h;
		overhead_data.top = overhead_data.left = 0;
		overhead_data.scale = view->overhead_map_scale;
		overhead_data.mode = _rendering_game_map;
		overhead_data.origin.x = view->origin.x;
		overhead_data.origin.y = view->origin.y;
		// D-left/right pressed again: only the lines, over the view just drawn. Under a
		// green liquid (sewage, goo, Jjaro) in another colour: green is lost in its tint
		extern int n64_map_lines_only;	// OverheadMap_SDL.cpp
		if (map_is_translucent()) {
			const short under = n64_player_submerged_fade(current_player_index);
			n64_map_lines_only = under == _effect_under_sewage || under == _effect_under_goo || under == _effect_under_jjaro ? 2 : 1;
		}
		n64_map_begin(mr.x, mr.y, mr.w, mr.h);
		n64_map_rdp = true;
		_render_overhead_map(&overhead_data);
		n64_map_rdp = false;
		n64_map_end();
		n64_hold_update = true;
		n64_map_draw_texts(main_surface, mr.x & ~3, mr.y);
		n64_hold_update = false;
		n64_map_lines_only = 0;
		if (!map_is_translucent()) MainScreenUpdateRect(0, 0, 0, 0);	// (render_screen shows the view, not the full map)
		return;
	}
#endif
#ifdef A1_N64
	n64_ensure_map_buffer();
#endif
	SDL_FillRect(Map_Buffer, NULL, SDL_MapRGB(Map_Buffer->format, 0, 0, 0));

	SDL_Rect maprect = Screen::instance()->map_rect();
	overhead_data.half_width = maprect.w >> 1;
	overhead_data.half_height = maprect.h >> 1;
	overhead_data.width = maprect.w;
	overhead_data.height = maprect.h;
	overhead_data.top = overhead_data.left = 0;

	overhead_data.scale = view->overhead_map_scale;
	overhead_data.mode = _rendering_game_map;
	overhead_data.origin.x = view->origin.x;
	overhead_data.origin.y = view->origin.y;

	_set_port_to_map();
	_render_overhead_map(&overhead_data);
	_restore_port();
}


/*
 *  Get world view destination frame for given screen size
 */

void calculate_destination_frame(short size, bool high_resolution, Rect *frame)
{
	frame->left = frame->top = 0;

	// Calculate destination frame
	switch (size) {
		case _full_screen:
			frame->right = DESIRED_SCREEN_WIDTH;
			frame->bottom = DESIRED_SCREEN_HEIGHT;
			break;
		case _100_percent:
			frame->right = DEFAULT_WORLD_WIDTH;
			frame->bottom = DEFAULT_WORLD_HEIGHT;
			break;
		case _75_percent:
			frame->right = 3 * DEFAULT_WORLD_WIDTH / 4;
			frame->bottom = 3 * DEFAULT_WORLD_HEIGHT / 4;
			break;
		case _50_percent:
			frame->right = DEFAULT_WORLD_WIDTH / 2;
			frame->bottom = DEFAULT_WORLD_HEIGHT / 2;
			break;
	}
	
	if (size != _full_screen) {
		int dx = (DEFAULT_WORLD_WIDTH - frame->right) / 2;
		int dy = (DEFAULT_WORLD_HEIGHT - frame->bottom) / 2;
		frame->top += dy;
		frame->left += dx;
		frame->bottom += dy;
		frame->right += dx;
	}
}


/*
 *  Draw dithered black pattern over world window
 */

template <class T>
static inline void draw_pattern_rect(T *p, int pitch, uint32 pixel, const SDL_Rect &r)
{
	p += r.y * pitch / sizeof(T) + r.x;
	for (int y=0; y<r.h; y++) {
		for (int x=y&1; x<r.w; x+=2)
			p[x] = pixel;
		p += pitch / sizeof(T);
	}
}

static void darken_world_window(void)
{
#ifdef A1_N64
	n64_rdp_sync();	// (drawn on by the CPU)
#endif
	// Get world window bounds
	SDL_Rect r = Screen::instance()->window_rect();

#ifdef HAVE_OPENGL
	if (MainScreenIsOpenGL()) {

		// Save current state
		glPushAttrib(GL_ALL_ATTRIB_BITS);

		// Disable everything but alpha blending
		glDisable(GL_DEPTH_TEST);
		glDisable(GL_ALPHA_TEST);
		glEnable(GL_BLEND);
		glDisable(GL_TEXTURE_2D);
		glDisable(GL_FOG);
		glDisable(GL_SCISSOR_TEST);
		glDisable(GL_STENCIL_TEST);

		// Direct projection
		glMatrixMode(GL_PROJECTION);
		glPushMatrix();
		glLoadIdentity();
		glOrtho(0.0, GLdouble(main_surface->w), GLdouble(main_surface->h), 0.0, 0.0, 1.0);
		glMatrixMode(GL_MODELVIEW);
		glPushMatrix();
		glLoadIdentity();

		// Draw 50% black rectangle
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glColor4f(0.0, 0.0, 0.0, 0.5);
		OGL_RenderRect(r);

		// Restore projection and state
		glPopMatrix();
		glMatrixMode(GL_PROJECTION);
		glPopMatrix();
		glPopAttrib();

//		MainScreenSwap();
		return;
	}
#endif

	// Get black pixel value
	uint32 pixel = SDL_MapRGB(main_surface->format, 0, 0, 0);

	// Lock surface
	if (SDL_MUSTLOCK(main_surface))
		if (SDL_LockSurface(main_surface) < 0)
			return;

	// Draw pattern
	switch (main_surface->format->BytesPerPixel) {
		case 1:
			draw_pattern_rect((pixel8 *)main_surface->pixels, main_surface->pitch, pixel, r);
			break;
		case 2:
			draw_pattern_rect((pixel16 *)main_surface->pixels, main_surface->pitch, pixel, r);
			break;
		case 4:
			draw_pattern_rect((pixel32 *)main_surface->pixels, main_surface->pitch, pixel, r);
			break;
	}

	// Unlock surface
	if (SDL_MUSTLOCK(main_surface))
		SDL_UnlockSurface(main_surface);

	MainScreenUpdateRects(1, &r);
}


/*
 *  Validate world window
 */

void validate_world_window(void)
{
	RequestDrawingTerm();
}


/*
 *  Draw the HUD or terminal (non-OpenGL)
 */

void DrawSurface(SDL_Surface *s, SDL_Rect &dest_rect, SDL_Rect &src_rect)
{
#ifdef A1_N64
	// Scale while blitting instead of making a rescaled copy of the whole
	// surface every time (a 75-300 KB allocation per draw).
	if (s) {
		SDL_Rect sr = src_rect, dr = dest_rect;
		SDL_BlitScaled(s, &sr, main_surface, &dr);
		if (!Screen::instance()->lua_hud() || (get_game_state() != _game_in_progress))
			MainScreenUpdateRects(1, &dest_rect);
	}
	return;
#endif
	if (s) {
		SDL_Rect new_src_rect = {src_rect.x, src_rect.y, src_rect.w, src_rect.h};
		SDL_Surface *surface = s;
		if (dest_rect.w != src_rect.w || dest_rect.h != src_rect.h)
		{
			double x_scale = dest_rect.w / (double) src_rect.w;
			double y_scale = dest_rect.h / (double) src_rect.h;
			surface = rescale_surface(s, static_cast<int>(s->w * x_scale), static_cast<int>(s->h * y_scale));
			new_src_rect.x = static_cast<Sint16>(new_src_rect.x * x_scale);
			new_src_rect.y = static_cast<Sint16>(new_src_rect.y * y_scale);
			new_src_rect.w = static_cast<Uint16>(new_src_rect.w * x_scale);
			new_src_rect.h = static_cast<Uint16>(new_src_rect.h * y_scale);
		}
		SDL_BlitSurface(surface, &new_src_rect, main_surface, &dest_rect);
		if (!Screen::instance()->lua_hud() || (get_game_state() != _game_in_progress))
			MainScreenUpdateRects(1, &dest_rect);
		
		if (surface != s)
			SDL_FreeSurface(surface);
	}
}

#ifdef A1_N64
// The 640x480 menu/intro picture buffer (600 KB) is only needed outside levels.
extern void n64_release_dialog_surface();
void n64_ensure_intro_buffer()
{
	if (!Intro_Buffer)
		Intro_Buffer = SDL_CreateRGBSurface(SDL_SWSURFACE, menu_width(), menu_height(), A1_SCREEN_BUFFER_FORMAT);
}
void n64_release_preloaded_pictures();
void n64_menu_free();	// src/menu_n64.cpp
void n64_release_menu_buffers()
{
	n64_release_preloaded_pictures();
	n64_menu_free();
	if (Intro_Buffer) { SDL_FreeSurface(Intro_Buffer); Intro_Buffer = NULL; }
	if (Intro_Buffer_corrected) { SDL_FreeSurface(Intro_Buffer_corrected); Intro_Buffer_corrected = NULL; }
	n64_release_dialog_surface();

	// The main surface is still menu-sized (640x480) here; the switch to the
	// game size normally happens after the level has loaded. Switch it now
	// (with its texture and the renderer's logical size) so the level's
	// graphics have that memory. change_screen_mode() later finds them at the
	// right size and keeps them.
	short w = std::max(screen_mode.width, static_cast<short>(A1_MIN_GAME_WIDTH));
	short h = std::max(screen_mode.height, static_cast<short>(A1_MIN_GAME_HEIGHT));
	get_auto_resolution_size(&w, &h, &screen_mode);
	if (main_surface && main_render && (main_surface->w > w || main_surface->h > h)) {
		if (main_texture) { SDL_DestroyTexture(main_texture); main_texture = NULL; }
		SDL_FreeSurface(main_surface);
		main_surface = SDL_CreateRGBSurface(SDL_SWSURFACE, w, h, A1_SCREEN_BUFFER_FORMAT);
		main_texture = SDL_CreateTexture(main_render, pixel_format_32.format, SDL_TEXTUREACCESS_STREAMING, w, h);
		SDL_RenderSetLogicalSize(main_render, w, h);
		SDL_FillRect(main_surface, NULL, 0);
	}
	extern void n64_note_level_memory();	// interface.cpp
	n64_note_level_memory();
}
#endif

#ifdef A1_N64
#include "n64_prof.h"
#endif
void draw_intro_screen(void)
{
#ifdef A1_N64
	N64ProfScope n64_prof_(N64_PROF_FADE);
#endif
	if (fade_blacked_screen())
		return;
#ifdef A1_N64
	if (!Intro_Buffer)	// released for a level; nothing drawn into it since
		return;
#endif
	
	SDL_Rect src_rect = { 0, 0, Intro_Buffer->w, Intro_Buffer->h };
	SDL_Rect dst_rect = { 0, 0, src_rect.w, src_rect.h};
	
#ifdef HAVE_OPENGL
	if (OGL_IsActive()) {
		if (intro_buffer_changed) {
			SDL_SetSurfaceBlendMode(Intro_Buffer, SDL_BLENDMODE_NONE);
			Intro_Blitter.Load(*Intro_Buffer);
			intro_buffer_changed = false;
		}
		OGL_Blitter::BoundScreen();
		OGL_ClearScreen();
		short ui_scale = screen_mode.ui_scale_level;
		Intro_Blitter.nearFilter = (ui_scale > 0 && ui_scale < 5)
			? GL_NEAREST
			: GL_LINEAR;
		Intro_Blitter.Draw(dst_rect);
		
		glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		OGL_DoFades(dst_rect.x, dst_rect.y, dst_rect.x + dst_rect.w, dst_rect.y + dst_rect.h);		
		OGL_SwapBuffers();
	} else
#endif
	{
#ifdef A1_N64
		// Faded frames on the 320x240 menus (src/menu_n64.cpp): the RDP copies
		// the picture to the screen and draws black over it, as see-through as
		// the fade is bright (eased, dithered); no colour correction by the CPU.
		// Menu fades only go to and from black, so the gamma table's top entry
		// says how far along they are.
		{	// the main menu, its background turning: the RDP draws its frames (src/menu_n64.cpp)
			extern bool n64_menu_spin_showing();
			extern void n64_menu_spin_frame(int highlight);
			extern int n64_main_menu_highlight();
			// (not during a fade: those show the still copy. The colours needn't be
			// the default ones: after the menu's fade-in they can be a hair off,
			// and the still copy, an old angle, flashed up on each move)
			// (nor a fade's first step, drawn before it counts as started: the
			// colours tell, all but full: a frame at full brightness flashed up
			// just before the menu's fade-in)
			bool bright = using_default_gamma;
			if (!bright) {
				const int top = (n64_screen_clut_count > 0 ? n64_screen_clut_count : 256) - 1;
				bright = (current_gamma_r[top] + current_gamma_g[top] + current_gamma_b[top]) / (3 * 65535.0f) > 0.97f;
			}
			extern bool n64_menu_spin_live();
			if (n64_menu_spin_showing() && !n64_menu_spin_live() && fade_finished()) { intro_buffer_changed = false; return; }	// (faded out, on its way to a game: nothing more of it, the still copy flashed up)
			extern bool n64_menu_title_showing();
			extern void n64_menu_title_frame(int black);
			if (bright && fade_finished() && n64_menu_title_showing()) { n64_menu_title_frame(0); intro_buffer_changed = false; return; }	// (the title at 640x480)
			if (bright && fade_finished() && n64_menu_spin_live()) { n64_menu_spin_frame(n64_main_menu_highlight()); intro_buffer_changed = false; return; }
		}
#ifdef N64_RDP
		// (The title screens and the turning menu: always, a fade's last step too,
		// its colours the default ones: the still 320x240 copy showed for a moment)
		extern bool n64_menu_spin_showing();
		extern bool n64_menu_title_showing();
		if ((!using_default_gamma || n64_menu_spin_showing() || n64_menu_title_showing()) && Intro_Buffer->w == 320 && Intro_Buffer->h == 240 &&
			Intro_Buffer->format->BytesPerPixel == 2 && Intro_Buffer->format->Gmask == 0x07C0)
		{
			const int top = (n64_screen_clut_count > 0 ? n64_screen_clut_count : 256) - 1;
			float f = (current_gamma_r[top] + current_gamma_g[top] + current_gamma_b[top]) / (3 * 65535.0f);
			if (f < 0) f = 0;
			if (f > 1 || using_default_gamma) f = 1;
			const float e = f * f * (3 - 2 * f);	// eased: starts and ends gently
			extern bool n64_menu_spin_showing();
			extern void n64_menu_spin_frame_black(int highlight, int black);
			extern bool n64_menu_title_showing();
			extern void n64_menu_title_frame(int black);
			extern int n64_main_menu_highlight();
			if (n64_menu_spin_showing())	// the main menu fading, its background turning on as it does
				n64_menu_spin_frame_black(n64_main_menu_highlight(), (int) lroundf(255 * (1 - e)));
			else if (n64_menu_title_showing())
				n64_menu_title_frame((int) lroundf(255 * (1 - e)));
			else
			sdl_n64_present_layers((const uint16_t *) Intro_Buffer->pixels, Intro_Buffer->pitch, NULL, 0, (int) lroundf(255 * (1 - e)));
			intro_buffer_changed = false;
			return;
		}
#endif
		// Faded frames (fade in/out of menus and pictures): colour-correct
		// straight into the screen surface, and only the pixels the screen
		// shows (it takes every other pixel of 640x480), through small
		// per-channel tables. No 600 KB buffer, a quarter of the work.
		if (!using_default_gamma && main_surface && Intro_Buffer->format->BytesPerPixel == 2 &&
			main_surface->format->BytesPerPixel == 2 && main_surface->w == Intro_Buffer->w && main_surface->h == Intro_Buffer->h)
		{
			const SDL_PixelFormat *sf = Intro_Buffer->format, *df = main_surface->format;
			uint16 lr[64], lg[64], lb[64];
			for (int k = 0; k < 64; k++) {
				int vr = (k << sf->Rloss) & 0xff, vg = (k << sf->Gloss) & 0xff, vb = (k << sf->Bloss) & 0xff;
				lr[k] = (uint16) ((((current_gamma_r[vr] >> 8) >> df->Rloss) << df->Rshift) & df->Rmask);
				lg[k] = (uint16) ((((current_gamma_g[vg] >> 8) >> df->Gloss) << df->Gshift) & df->Gmask);
				lb[k] = (uint16) ((((current_gamma_b[vb] >> 8) >> df->Bloss) << df->Bshift) & df->Bmask);
			}
			const uint32 rm = sf->Rmask, gm = sf->Gmask, bm = sf->Bmask;
			const int rs = sf->Rshift, gs = sf->Gshift, bs = sf->Bshift;
			const int step = (int) (2 * 320 <= Intro_Buffer->w ? 2 : 1);
			for (int y = 0; y < Intro_Buffer->h; y += step) {
				const uint16 *sp = (const uint16 *) ((const uint8 *) Intro_Buffer->pixels + y * Intro_Buffer->pitch);
				uint16 *dp = (uint16 *) ((uint8 *) main_surface->pixels + y * main_surface->pitch);
				for (int x = 0; x < Intro_Buffer->w; x += step) {
					uint16 px = sp[x];
					dp[x] = lr[(px & rm) >> rs] | lg[(px & gm) >> gs] | lb[(px & bm) >> bs];
				}
			}
			MainScreenUpdateRects(1, &dst_rect);
			intro_buffer_changed = false;
			return;
		}
#endif
		SDL_Surface *s = Intro_Buffer;
		if (!using_default_gamma) {
#ifdef A1_N64
			if (!Intro_Buffer_corrected)
				Intro_Buffer_corrected = SDL_CreateRGBSurface(SDL_SWSURFACE, menu_width(), menu_height(), A1_SCREEN_BUFFER_FORMAT);
#endif
			apply_gamma(Intro_Buffer, Intro_Buffer_corrected);
			SDL_SetSurfaceBlendMode(Intro_Buffer_corrected, SDL_BLENDMODE_NONE);
			s = Intro_Buffer_corrected;
		}
		DrawSurface(s, dst_rect, src_rect);
#ifdef A1_N64	// only needed while drawing a faded frame: free it so picture loading has the room
		if (Intro_Buffer_corrected) {
			SDL_FreeSurface(Intro_Buffer_corrected);
			Intro_Buffer_corrected = NULL;
		}
#endif
		intro_buffer_changed = false;
	}
}

#ifdef A1_N64
extern void ensure_HUD_buffer(void);
extern SDL_Surface *n64_hud_stash_in;
static bool n64_term_palette_stale = true;
// Reserved with the terminal buffer: terminal pictures decode here (images.cpp)
void *n64_terminal_scratch = NULL;
size_t n64_terminal_scratch_size = 0;
#define N64_TERMINAL_SCRATCH (320 * 320)	// 100 KB: pictures up to e.g. 320x320 or 400x256
void n64_ensure_term_buffer()
{
	if (!Screen::instance()->hud()) {
		// No HUD (the N64 default): the terminal has its own 8-bit buffer,
		// created at level start (marathon2.cpp) while memory is still in one
		// piece, and kept for the level. Its palette is refreshed each time a
		// terminal opens, since levels and fades change the game's palette.
		screen_rectangle *term_rect = get_interface_rectangle(_terminal_screen_rect);
		int w = RECTANGLE_WIDTH(term_rect), h = RECTANGLE_HEIGHT(term_rect);
		if (!n64_low_ram) { w = 576; h = 432; }	// 8 MB: room for the 640x480 layout; the small one uses its top left corner
		// extra rows beyond the terminal: the overhead map borrows this
		// buffer (n64_ensure_map_buffer) and needs 320x240 at 16 bits
		int hh = h;
#if defined(N64_RDP)
		// (4 MB: the RDP draws the map straight onto the screen, so only the
		// chapter screens' 282x212 pictures need more room than a terminal)
		const size_t want = n64_low_ram ? 282 * 212 : 320 * 240 * 2;
#else
		const size_t want = 320 * 240 * 2;
#endif
		if (w > 0 && (size_t) w * hh < want) hh = (int) ((want + w - 1) / w);
		if (!Term_Buffer && n64_low_ram) {	// 4 MB: in the sprite cache, idle while this is in use
			extern void *n64_sprite_cache_lend(size_t n);	// RenderMain/Rasterizer_N64.cpp
			void *px = n64_sprite_cache_lend((size_t) w * hh);
			if (px) {
				Term_Buffer = SDL_CreateRGBSurfaceFrom(px, w, hh, 8, w, 0, 0, 0, 0);
				n64_term_lent = Term_Buffer != NULL;
				n64_term_palette_stale = true;
			}
		}
		if (!Term_Buffer) {
			Term_Buffer = SDL_CreateRGBSurface(SDL_SWSURFACE, w, hh, 8, 0, 0, 0, 0);
			n64_term_palette_stale = true;
		}
		if (!Term_Buffer)
			alert_out_of_memory();
		if (!n64_terminal_scratch && !n64_low_ram) {	// (4 MB: none; pictures and saves use the heap)
			n64_terminal_scratch = malloc(N64_TERMINAL_SCRATCH);
			n64_terminal_scratch_size = n64_terminal_scratch ? N64_TERMINAL_SCRATCH : 0;
		}
		if (n64_term_palette_stale && world_pixels && world_pixels->format->palette) {
			SDL_SetPaletteColors(Term_Buffer->format->palette, world_pixels->format->palette->colors, 0, 256);
			n64_term_palette_stale = false;
		}
		return;
	}
	if (!Term_Buffer) {
		// 8-bit with the game's palette, like the HUD, and no memory of its
		// own: it borrows rows 0-319 of the 640x480 HUD buffer, which the
		// visible HUD (rows 320-479) doesn't use. Those rows otherwise hold a
		// copy of the HUD panel picture, reloaded when the terminal closes.
		// Colours are mapped to the nearest palette entry when drawn.
		screen_rectangle *term_rect = get_interface_rectangle(_terminal_screen_rect);
		int w = RECTANGLE_WIDTH(term_rect), h = RECTANGLE_HEIGHT(term_rect);
		ensure_HUD_buffer();
		if (!HUD_Buffer || w > HUD_Buffer->w || h > 320 || HUD_Buffer->format->BitsPerPixel != 8)
			alert_out_of_memory();
		Term_Buffer = SDL_CreateRGBSurfaceFrom(HUD_Buffer->pixels, w, h, 8, HUD_Buffer->pitch, 0, 0, 0, 0);
		if (!Term_Buffer)
			alert_out_of_memory();
		n64_hud_stash_in = NULL;
		if (world_pixels && world_pixels->format->palette)
			SDL_SetPaletteColors(Term_Buffer->format->palette, world_pixels->format->palette->colors, 0, 256);
	}
}
// The terminal is closed: give the rows back and redraw the HUD frame.
// (Without a HUD the terminal keeps its own buffer; only its palette is
// refreshed next time.)
void n64_release_term_buffer()
{
	if (!Screen::instance()->hud()) {
		n64_term_palette_stale = true;
		if (n64_low_ram && Term_Buffer) {	// 4 MB: not kept (in the sprite cache, or made just for this): given back
			SDL_FreeSurface(Term_Buffer);	// (a lent one's pixels aren't its own: only the surface goes)
			Term_Buffer = NULL;
			if (n64_term_lent) {
				extern void n64_sprite_cache_return();
				n64_sprite_cache_return();
				n64_term_lent = false;
			}
		}
		return;
	}
	if (Term_Buffer) {
		SDL_FreeSurface(Term_Buffer);
		Term_Buffer = NULL;
		draw_interface();
	}
}
// The game has ended (interface.cpp's finish_game): the level's buffers that
// otherwise stay (the no-HUD terminal buffer, the terminal pictures' scratch,
// the sprite cache), so the menu's pictures have room. The next level makes
// them again.
void n64_sprite_stream_free();	// RenderMain/Rasterizer_N64.cpp
void n64_release_level_buffers()
{
	sdl_n64_terminal_unreserve();
	if (Term_Buffer && !Screen::instance()->hud()) {
		SDL_FreeSurface(Term_Buffer);
		Term_Buffer = NULL;
		n64_term_palette_stale = true;
	}
	n64_term_lent = false;	// (the sprite cache is given back below)
	free(n64_terminal_scratch); n64_terminal_scratch = NULL; n64_terminal_scratch_size = 0;
	n64_sprite_stream_free();
	if (n64_low_ram) {	// 4 MB: the level's graphics too (sets, textures, the level area), for the menu and the next map
		extern void n64_unload_level_collections();	// shapes.cpp
		n64_unload_level_collections();
		extern void n64_rdp_textures_clear();
		n64_rdp_textures_clear();
		extern void n64_level_area_release();
		n64_level_area_release();
	}
}
#endif

/*
 *  Clear screen
 */

void clear_screen(bool update)
{
#ifdef HAVE_OPENGL
	if (MainScreenIsOpenGL()) {
		OGL_ClearScreen();
		if (update) {
			MainScreenSwap();
			OGL_ClearScreen();
		}
	} else 
#endif
	{
		SDL_FillRect(main_surface, NULL, SDL_MapRGB(main_surface->format, 0, 0, 0));
		if (update) MainScreenUpdateRect(0, 0, 0, 0);
	}

	clear_next_screen = true;
}

void clear_screen_margin()
{
#ifdef HAVE_OPENGL
	if (MainScreenIsOpenGL()) {
		OGL_ClearScreen();
        return;
	}
#endif
    SDL_Rect r, wr, dr;
    wr = Screen::instance()->window_rect();
    if (world_view->terminal_mode_active)
        dr = Screen::instance()->term_rect();
    else if (world_view->overhead_map_active && !map_is_translucent())
        dr = Screen::instance()->map_rect();
    else
        dr = Screen::instance()->view_rect();

	dr.x -= wr.x;
	dr.y -= wr.y;
	if (Screen::instance()->hud() && !Screen::instance()->lua_hud())
		wr.h -= Screen::instance()->hud_rect().h;
	
    if (dr.x > 0)
    {
        r.x = wr.x;
        r.y = wr.y;
        r.w = dr.x;
        r.h = wr.h;
        SDL_FillRect(main_surface, &r, SDL_MapRGB(main_surface->format, 0, 0, 0));
    }
    if ((dr.x + dr.w) < wr.w)
    {
        r.x = wr.x + dr.x + dr.w;
        r.y = wr.y;
        r.w = wr.w - (dr.x + dr.w);
        r.h = wr.h;
        SDL_FillRect(main_surface, &r, SDL_MapRGB(main_surface->format, 0, 0, 0));
    }
    if (dr.y > 0)
    {
        r.x = wr.x + dr.x;
        r.y = wr.y;
        r.w = dr.x + dr.w;
        r.h = dr.y;
        SDL_FillRect(main_surface, &r, SDL_MapRGB(main_surface->format, 0, 0, 0));
    }
    if ((dr.y + dr.h) < wr.h)
    {
        r.x = wr.x + dr.x;
        r.y = wr.y + dr.y + dr.h;
        r.w = dr.x + dr.w;
        r.h = wr.h - (dr.y + dr.h);
        SDL_FillRect(main_surface, &r, SDL_MapRGB(main_surface->format, 0, 0, 0));
    }
}

bool MainScreenVisible()
{
	return (main_screen != NULL);
}
int MainScreenLogicalWidth()
{
	return (main_surface ? main_surface->w : 0);
}
int MainScreenLogicalHeight()
{
	return (main_surface ? main_surface->h : 0);
}
int MainScreenWindowWidth()
{
	int w = 0;
	SDL_GetWindowSize(main_screen, &w, NULL);
	return w;
}
int MainScreenWindowHeight()
{
	int h = 0;
	SDL_GetWindowSize(main_screen, NULL, &h);
	return h;
}
int MainScreenPixelWidth()
{
	int w = 0;
	int dummy = 0;				// SDL 2.24/Win crashes if you pass nullptr
#ifdef HAVE_OPENGL
	if (MainScreenIsOpenGL())
		SDL_GL_GetDrawableSize(main_screen, &w, &dummy);
	else
#endif
		SDL_GetRendererOutputSize(main_render, &w, &dummy);
	return w;
}
int MainScreenPixelHeight()
{
	int h = 0;
	int dummy = 0;				// SDL 2.24/Win crashes if you pass nullptr
#ifdef HAVE_OPENGL
	if (MainScreenIsOpenGL())
		SDL_GL_GetDrawableSize(main_screen, &dummy, &h);
	else
#endif
		SDL_GetRendererOutputSize(main_render, &dummy, &h);
	return h;
}
float MainScreenPixelScale()
{
	return MainScreenPixelWidth() / static_cast<float>(MainScreenWindowWidth());
}
bool MainScreenIsOpenGL()
{
	return (main_screen && !main_render);
}
void MainScreenSwap()
{
	SDL_GL_SwapWindow(main_screen);
}
void MainScreenCenterMouse()
{
	int w, h;
	SDL_GetWindowSize(main_screen, &w, &h);
	SDL_WarpMouseInWindow(main_screen, w/2, h/2);
}
SDL_Surface *MainScreenSurface()
{
	return main_surface;
}
SDL_Window* MainScreenWindow()
{
	return main_screen;
}
void MainScreenUpdateRect(int x, int y, int w, int h)
{
#ifdef A1_N64
	if (n64_hold_update) return;
#endif
	SDL_Rect r;
	r.x = x;
	r.y = y;
	r.w = w;
	r.h = h;
	MainScreenUpdateRects(1, &r);
}
void MainScreenUpdateRects(size_t count, const SDL_Rect *rects)
{
	SDL_UpdateTexture(main_texture, NULL, main_surface->pixels, main_surface->pitch);
	SDL_RenderClear(main_render);
	SDL_RenderCopy(main_render, main_texture, NULL, NULL);
//	for (size_t i = 0; i < count; ++i) {
//		SDL_RenderCopy(main_render, main_texture, &rects[i], &rects[i]);
//	}
	SDL_RenderPresent(main_render);
}
