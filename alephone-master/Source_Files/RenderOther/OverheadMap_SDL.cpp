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
 *  OverheadMap_SDL.cpp -- Subclass of OverheadMapClass for rendering with SDL
 */

#include "cseries.h"

#include "OverheadMap_SDL.h"
#include "map.h"
#include "screen_drawing.h"


// From screen_sdl.cpp
extern SDL_Surface *draw_surface;

#if defined(A1_N64) && defined(N64_RDP)
// the game's map: drawn by the RDP (Rasterizer_N64.cpp), straight onto the
// screen; text is kept for after (the CPU draws it once the RDP is done)
#include <string>
#include <vector>
bool n64_map_rdp;	// set by screen.cpp's render_overhead_map
int n64_map_lines_only;	// (likewise) 1: over the view, so no floors and no names; 2: and under a green liquid
void n64_map_polygon(const world_point2d *v, int n, uint8 r, uint8 g, uint8 b);
void n64_map_line(const world_point2d *v1, const world_point2d *v2, uint8 r, uint8 g, uint8 b, int pen);
void n64_map_rect(int x, int y, int w, int h, uint8 r, uint8 g, uint8 b);
struct n64_map_text { std::string text; int x, y; rgb_color color; const font_info *font; short style; };
static std::vector<n64_map_text> n64_map_texts;
// (screen.cpp) the text, once the RDP has finished: onto s, moved by x0, y0
extern int n64_map_mirror_w;	// Rasterizer_N64.cpp: Mirror Mode: how wide the map just turned round is, else 0
void n64_map_draw_texts(SDL_Surface *s, int x0, int y0)
{
	const int mirror_w = n64_map_mirror_w;	// (the names go where their places went, the right way round)
	for (auto &t : n64_map_texts)
		::draw_text(s, t.text.c_str(), x0 + (mirror_w ? mirror_w - t.x - text_width(t.text.c_str(), t.font, t.style) : t.x), y0 + t.y,
			SDL_MapRGB(s->format, t.color.red >> 8, t.color.green >> 8, t.color.blue >> 8), t.font, t.style);
	n64_map_texts.clear();
}
#define N64C(c) (uint8) ((c).red >> 8), (uint8) ((c).green >> 8), (uint8) ((c).blue >> 8)
#endif


/*
 *  Draw polygon
 */

static world_point2d *vertex_array = NULL;	// (draw_polygon's: here so that it can be given back)
static int max_vertices = 0;
#ifdef A1_N64
void n64_map_draw_forget()	// a game has ended: what the map made when it was first opened
{
	delete[] vertex_array; vertex_array = NULL; max_vertices = 0;
#ifdef N64_RDP
	std::vector<n64_map_text>().swap(n64_map_texts);
#endif
}
#endif
void OverheadMap_SDL_Class::draw_polygon(short vertex_count, short *vertices, rgb_color& color)
{
#if defined(A1_N64) && defined(N64_RDP)
	if (n64_map_lines_only) return;
#endif
	// Reallocate vertex array if necessary
	if (vertex_count > max_vertices) {
		delete[] vertex_array;
		vertex_array = new world_point2d[vertex_count];
		max_vertices = vertex_count;
	}

	// Copy vertex array
	for (int i=0; i<vertex_count; i++)
		vertex_array[i] = GetVertex(vertices[i]);

#if defined(A1_N64) && defined(N64_RDP)
	if (n64_map_rdp) { n64_map_polygon(vertex_array, vertex_count, N64C(color)); return; }
#endif
	// Get color
	uint32 pixel = SDL_MapRGB(draw_surface->format, color.red >> 8, color.green >> 8, color.blue >> 8);

	// Draw polygon
	::draw_polygon(draw_surface, vertex_array, vertex_count, pixel);
}


/*
 *  Draw line
 */

void OverheadMap_SDL_Class::draw_line(short *vertices, rgb_color &color, short pen_size)
{
	// Get start and end points
	world_point2d *v1 = &GetVertex(vertices[0]);
	world_point2d *v2 = &GetVertex(vertices[1]);
#if defined(A1_N64) && defined(N64_RDP)
	if (n64_map_rdp) {
		if (n64_map_lines_only == 2 && !color.red && !color.blue)	// (the green lines: magenta, as bright as they were)
			n64_map_line(v1, v2, color.green >> 8, color.green >> 10, color.green >> 8, pen_size);
		else n64_map_line(v1, v2, N64C(color), pen_size);
		return;
	}
#endif

	// Get color
	uint32 pixel = SDL_MapRGB(draw_surface->format, color.red >> 8, color.green >> 8, color.blue >> 8);

	// Draw line
	::draw_line(draw_surface, v1, v2, pixel, pen_size);
}


/*
 *  Draw "thing" (object)
 */

void OverheadMap_SDL_Class::draw_thing(world_point2d &center, rgb_color &color, short shape, short radius)
{
	// Adjust object display so that objects get properly centered
	int raddown = int(0.75 * radius);
	int radup = int(1.5 * radius);
	SDL_Rect r = {center.x - raddown, center.y - raddown, radup, radup};
#if defined(A1_N64) && defined(N64_RDP)
	if (n64_map_rdp) {
		if (shape == _rectangle_thing) n64_map_rect(r.x, r.y, r.w, r.h, N64C(color));
		else if (shape == _circle_thing) {
			world_point2d circle[8] = {
				{int16(-0.75 * radius + center.x), int16(-0.30 * radius + center.y)},
				{int16(-0.75 * radius + center.x), int16(+0.30 * radius + center.y)},
				{int16(-0.30 * radius + center.x), int16(+0.75 * radius + center.y)},
				{int16(+0.30 * radius + center.x), int16(+0.75 * radius + center.y)},
				{int16(+0.75 * radius + center.x), int16(+0.30 * radius + center.y)},
				{int16(+0.75 * radius + center.x), int16(-0.30 * radius + center.y)},
				{int16(+0.30 * radius + center.x), int16(-0.75 * radius + center.y)},
				{int16(-0.30 * radius + center.x), int16(-0.75 * radius + center.y)}
			};
			for (int i = 0; i < 8; i++) n64_map_line(circle + i, circle + (i + 1) % 8, N64C(color), 2);
		}
		return;
	}
#endif

	// Get color
	uint32 pixel = SDL_MapRGB(draw_surface->format, color.red >> 8, color.green >> 8, color.blue >> 8);

	// Draw thing
	switch (shape) {
		case _rectangle_thing:
			SDL_FillRect(draw_surface, &r, pixel);
			break;
		case _circle_thing: {
			world_point2d circle[8] = {
				{int16(-0.75 * radius + center.x), int16(-0.30 * radius + center.y)},
				{int16(-0.75 * radius + center.x), int16(+0.30 * radius + center.y)},
				{int16(-0.30 * radius + center.x), int16(+0.75 * radius + center.y)},
				{int16(+0.30 * radius + center.x), int16(+0.75 * radius + center.y)},
				{int16(+0.75 * radius + center.x), int16(+0.30 * radius + center.y)},
				{int16(+0.75 * radius + center.x), int16(-0.30 * radius + center.y)},
				{int16(+0.30 * radius + center.x), int16(-0.75 * radius + center.y)},
				{int16(-0.30 * radius + center.x), int16(-0.75 * radius + center.y)}
			};
			for (int i=0; i<7; i++)
				::draw_line(draw_surface, circle + i, circle + i + 1, pixel, 2);
			::draw_line(draw_surface, circle + 7, circle, pixel, 2);
			break;
		}
	}
}


/*
 *  Draw player
 */

void OverheadMap_SDL_Class::draw_player(world_point2d &center, angle facing, rgb_color &color, short shrink, short front, short rear, short rear_theta)
{
	// Construct triangle vertices
	world_point2d triangle[3];
	triangle[0] = triangle[1] = triangle[2] = center;
	translate_point2d(triangle + 0, front >> shrink, facing);
	translate_point2d(triangle + 1, rear >> shrink, normalize_angle(facing + rear_theta));
	translate_point2d(triangle + 2, rear >> shrink, normalize_angle(facing - rear_theta));

#if defined(A1_N64) && defined(N64_RDP)
	if (n64_map_rdp && n64_map_lines_only) {	// (over the view the suit's own colour is too dark to find: cyan)
		n64_map_polygon(triangle, 3, 0, 255, 255);
		return;
	}
	if (n64_map_rdp) { n64_map_polygon(triangle, 3, N64C(color)); return; }
#endif
	// Get color
	uint32 pixel = SDL_MapRGB(draw_surface->format, color.red >> 8, color.green >> 8, color.blue >> 8);

	// Draw triangle
	::draw_polygon(draw_surface, triangle, 3, pixel);
}


/*
 *  Draw text
 */

void OverheadMap_SDL_Class::draw_text(world_point2d &location, rgb_color &color, char *text, FontSpecifier& FontData, short justify)
{
	// Load font
	const font_info *font = FontData.Info;
	short style = FontData.Style;

	// Find left-side location
	int xpos = location.x;
	if (justify == _justify_center)
		xpos -= text_width(text, font, style) / 2;
#if defined(A1_N64) && defined(N64_RDP)
	if (n64_map_lines_only) return;
	if (n64_map_rdp) { n64_map_texts.push_back({ text, xpos, location.y, color, font, style }); return; }
#endif
	
	// Get color
	uint32 pixel = SDL_MapRGB(draw_surface->format, color.red >> 8, color.green >> 8, color.blue >> 8);

	// Draw text
	::draw_text(draw_surface, text, xpos, location.y, pixel, font, style);
}


/*
 *  Draw path
 */

#if defined(A1_N64) && defined(N64_RDP)
static rgb_color n64_path_color;
#endif
void OverheadMap_SDL_Class::set_path_drawing(rgb_color &color)
{
#if defined(A1_N64) && defined(N64_RDP)
	n64_path_color = color;
	if (n64_map_rdp) return;
#endif
	path_pixel = SDL_MapRGB(draw_surface->format, color.red >> 8, color.green >> 8, color.blue >> 8);
}

void OverheadMap_SDL_Class::draw_path(short step, world_point2d &location)
{
#if defined(A1_N64) && defined(N64_RDP)
	if (n64_map_rdp) { if (step) n64_map_line(&path_point, &location, N64C(n64_path_color), 1); path_point = location; return; }
#endif
	if (step)
		::draw_line(draw_surface, &path_point, &location, path_pixel, 1);
	path_point = location;
}
