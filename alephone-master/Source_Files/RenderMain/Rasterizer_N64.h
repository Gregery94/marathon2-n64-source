/*
 * Rasterizer for the N64 port: draws Aleph One's 3D view with the N64's RDP
 * (graphics chip) instead of the CPU texture mappers in scottish_textures.cpp.
 *
 * Walls, floors and ceilings are drawn as perspective-correct textured
 * triangles, lit per vertex from Marathon's light levels; sprites (monsters,
 * items, the weapon in hand) as scaled textured rectangles. Everything is
 * drawn straight into the 16-bit screen surface. Textures are converted when a
 * level loads (shapes.cpp): walls and floors to 32x32 with 16 colours each
 * (the RDP holds 2 KB of palette texture at a time), sprites to plain 8-bit
 * images with index 0 transparent.
 *
 * Built only with N64_RDP (Makefile.n64: N64_RDP=1).
 */
#ifndef RASTERIZER_N64_H
#define RASTERIZER_N64_H

#if defined(A1_N64) && defined(N64_RDP)

#include "Rasterizer.h"

struct bitmap_definition;
struct rgb_color_value;

class Rasterizer_N64_Class : public RasterizerClass
{
public:
	void SetView(view_data& View) { view = &View; }
	void Begin();
	void End();
	void texture_horizontal_polygon(polygon_definition& textured_polygon);
	void texture_vertical_polygon(polygon_definition& textured_polygon);
	void texture_rectangle(rectangle_definition& textured_rectangle);

private:
	view_data *view = nullptr;
	void draw_vertical(polygon_definition& p);
	void draw_horizontal(polygon_definition& p);
	void draw_rectangle(rectangle_definition& r);
	void queue_polygon(int kind, const polygon_definition& p);
	void flush_queue();
};

// Textures for the RDP, built once a level's graphics are loaded and remapped
// to the shared palette (shapes.cpp: n64_rdp_build_collections). Returns true
// when one was built: the caller then shrinks the bitmap to a stub (the RDP
// draws from its own copy) and moves the key to the stub.
struct color_table;
void n64_rdp_textures_clear();
bool n64_rdp_build_texture(const bitmap_definition *bitmap, const color_table *palette, bool hires = false);
bool n64_rdp_set_rgba_wall(const bitmap_definition *b, const unsigned char *data);
bool n64_rdp_set_full_wall(const bitmap_definition *b, const unsigned char *data, const uint16_t *tlut);
bool n64_rdp_set_prebuilt_wall(const bitmap_definition *b, int S, bool alpha, const unsigned char idx[16], const unsigned char *ci4);
// calls mark(collection, low-level shape) for every control panel texture in the level (devices.cpp)
void n64_for_each_panel_shape(void (*mark)(short collection, short shape));
void n64_rdp_rekey(const bitmap_definition *from, const bitmap_definition *to);

#endif
#endif
