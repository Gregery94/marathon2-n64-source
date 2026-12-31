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
	
	Rendering Visibility-Tree Class
	by Loren Petrich,
	August 6, 2000
	
	Contains the finding of the visibility tree for rendering; from render.c
	
	Made [view_data *view] a member and removed it as an argument

Sep. 15, 2000 (Loren Petrich):
	Fixed stale-pointer bug in cast_render_ray() by using index instead of pointer to parent node.
	Added some code to keep parent and ParentIndex in sync.
	
Oct 13, 2000
	LP: replaced GrowableLists and ResizableLists with STL vectors
*/

#include "cseries.h"

#include "map.h"
#include "RenderVisTree.h"

#ifdef A1_N64
// The visibility pass walks rays through the map, corner by corner of each
// polygon: on the N64 that has to be cheap.
// - The map's polygons, corners and lines looked up directly (the accessors
//   are calls, each with its own range check, made for every corner).
// - The side-of-the-ray tests in 64-bit integers: they were doubles, each
//   test four conversions and two double multiplies on the N64's slow FPU.
//   Only their signs are used, and the values (whole world coordinates and
//   vectors) fit exactly, so the answers are the same.
//   (The arrays' addresses are in the pass's block, vis_hot below.)
#define get_polygon_data(i) (h->polygons + (i))
#define get_endpoint_data(i) (h->endpoints + (i))
#define get_line_data(i) (h->lines + (i))
typedef int64_t vis_cross_t;
#else
typedef CROSSPROD_TYPE vis_cross_t;
#endif

#ifdef A1_N64
// A compact copy of what the polygon step (next_polygon_along_line) reads,
// made when a level's map is first seen: each polygon's corners, neighbours,
// lines and sides in one record, and the corners' positions in a tight array.
// The step was bound by memory (about 10 us a polygon, mostly cache misses
// on the map's large records); now it reads one or two cache lines a polygon.
// (The map's polygons and corners don't move in a level: platforms only
// change heights.)
#include <vector>
#include "n64_fine_yaw.h"
#include <n64sys.h>	// C0_COUNT
#include <algorithm>
extern "C" int n64_low_ram;	// sdl2-n64: no Expansion Pak
uint32 n64_map_max_count(int k);	// Files/game_wad.cpp: the biggest level's counts
struct vis_poly {
	int16 vertex_count, pad;
	// (by corner: the few corners a step looks at are then in one or two cache lines)
#ifdef N64_GAME_INF	// (lines and sides read from the map's own record: 32 KB less on Infinity's biggest levels, or they don't fit in 4 MB)
	struct { int16 endpoint, adjacent; } c[MAXIMUM_VERTICES_PER_POLYGON];
#define VIS_POLY_LINE(p, polygon, k) (polygon)->line_indexes[k]
#define VIS_POLY_SIDE(p, polygon, k) (polygon)->side_indexes[k]
#else
	struct { int16 endpoint, adjacent, line, side; } c[MAXIMUM_VERTICES_PER_POLYGON];
#define VIS_POLY_LINE(p, polygon, k) (p)->c[k].line
#define VIS_POLY_SIDE(p, polygon, k) (p)->c[k].side
#endif
	int16 cx, cy;	// the polygon's centre (the fog's distance limit)
};
static std::vector<vis_poly> g_vis_polys;
static std::vector<world_point2d> g_vis_xy;
static const void *g_vis_of_polys, *g_vis_of_eps;
static int g_vis_np = -1, g_vis_ne = -1, g_vis_level = -1;
// 4 MB: room for the biggest level's copy, made when the map is (before the
// level's graphics break memory into pieces: allocate_map_for_counts), kept
void n64_vis_reserve()
{
	if (!n64_low_ram) return;
	g_vis_polys.reserve(n64_map_max_count(3));
	g_vis_xy.reserve(n64_map_max_count(0));
}
// a game has ended (n64_forget_game): the memory back, and the next map copied even if it's the same level
void n64_vis_forget()
{
	std::vector<vis_poly>().swap(g_vis_polys);
	std::vector<world_point2d>().swap(g_vis_xy);
	g_vis_np = g_vis_ne = g_vis_level = -1;
}
// (on its own, away from the pass's code: it runs once a level)
static void __attribute__((noinline, cold)) vis_pack_rebuild(int np, int ne)
{
	g_vis_of_polys = map_polygons; g_vis_of_eps = map_endpoints; g_vis_np = np; g_vis_ne = ne;
	g_vis_level = dynamic_world->current_level_number;
	if (n64_low_ram) {	// 4 MB: room for the biggest level's, kept (no new block at a level change)
		g_vis_polys.reserve(std::max<size_t>(np > 0 ? np : 0, n64_map_max_count(3)));
		g_vis_xy.reserve(std::max<size_t>(ne > 0 ? ne : 0, n64_map_max_count(0)));
	}
	g_vis_polys.assign(np > 0 ? np : 0, vis_poly{});
	for (int i = 0; i < np; i++) {
		const polygon_data *p = map_polygons + i;
		vis_poly &v = g_vis_polys[i];
		v.vertex_count = p->vertex_count;
		for (int k = 0; k < MAXIMUM_VERTICES_PER_POLYGON; k++) {
			v.c[k].endpoint = p->endpoint_indexes[k]; v.c[k].adjacent = p->adjacent_polygon_indexes[k];
#ifndef N64_GAME_INF
			v.c[k].line = p->line_indexes[k]; v.c[k].side = p->side_indexes[k];
#endif
		}
		v.cx = p->center.x; v.cy = p->center.y;
	}
	g_vis_xy.resize(ne > 0 ? ne : 0);
	for (int i = 0; i < ne; i++) g_vis_xy[i] = map_endpoints[i].vertex;
}
static inline void vis_pack_update()
{
	const int np = dynamic_world->polygon_count, ne = dynamic_world->endpoint_count;
	if (g_vis_of_polys == map_polygons && g_vis_of_eps == map_endpoints && g_vis_np == np && g_vis_ne == ne
		&& g_vis_level == dynamic_world->current_level_number) return;
	vis_pack_rebuild(np, ne);
}
// Fog (debug menu): a portal (a see-through line) farther than the fog's
// reach from the viewer is treated as solid, so nothing beyond it is walked,
// sorted or drawn; what shows through it is the sky or the fog colour.
// (Distance to the line itself, not a polygon's centre: a big courtyard
// floor next to the viewer has its centre far away.)
extern "C" int n64_fog_reach(void);
static inline bool vis_line_beyond(const world_point2d *o, const world_point2d *a, const world_point2d *b, float fog_d2)
{
	const float ax = a->x - o->x, ay = a->y - o->y, ex = b->x - a->x, ey = b->y - a->y;
	const float L = ex * ex + ey * ey;
	float t = L > 0 ? -(ax * ex + ay * ey) / L : 0;
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	const float px = ax + t * ex, py = ay + t * ey;
	return px * px + py * py > fog_d2;
}
// (a new level is noticed by vis_pack_update itself: the map's arrays, counts
// or level number change)
#endif

#ifdef A1_N64
// debug overlay: the visibility pass's parts, microseconds a frame (0 setup,
// 1 casting rays, 2 following them polygon by polygon, 3 clipping, 4 all of
// it), and counts (0 rays cast from the top, 1 polygons queued)
extern "C" { uint32_t n64_vis_us[5], n64_vis_n[2]; }
// Where things sit in memory decides how fast the pass is: both of the
// console's caches are direct-mapped (16 KB for code, 8 KB for data), so two
// things a multiple of that apart push each other out at every step, and which
// ones do changes with every build (13.0 against 15.5 ms with the same code).
// - Code: the pass's functions are in one section (VIS_CODE), so next to each
//   other; under 16 KB in all, they can't overlap, wherever they end up
//   (tools/check_vis_layout.py checks it after the link).
// - Data: what every step reads (the view, the arrays' addresses, the
//   counters) is copied into one block on the stack, right above the pass's
//   own frames, so block and frames can't overlap either.
#define VIS_CODE __attribute__((section(".text.n64_vis")))
struct __attribute__((aligned(16))) vis_hot {
	polygon_data *polygons;
	endpoint_data *endpoints;
	line_data *lines;
	const vis_poly *polys;
	const world_point2d *xy;
	uint16 *flags;
	uint8 *seen_polygons, *seen_lines;	// (the automap's bits)
	float fog_d2, yaw_c, yaw_s;
	uint32_t n[2], ticks[5];	// (ticks: the CPU's counter, 375/8 a microsecond)
	bool timed;	// (n64_prof_fine: the overlay shows the parts)
	bool fine_yaw, add_to_automap, mark_as_explored;
	// the view's fields the pass uses, by the same names: "view" is this block
	// in the pass's functions
	short screen_width, screen_height, half_screen_width, half_screen_height;
	short world_to_screen_x, world_to_screen_y, dtanpitch;
	angle yaw;
	world_point3d origin;
	long_vector2d left_edge, right_edge;

	explicit vis_hot(const view_data *v) :
		polygons(map_polygons), endpoints(map_endpoints), lines(map_lines),
		polys(g_vis_polys.data()), xy(g_vis_xy.data()), flags(render_flags),
		seen_polygons(automap_polygons), seen_lines(automap_lines),
		yaw_c(n64_yaw_c), yaw_s(n64_yaw_s), n{}, ticks{}, timed(n64_prof_fine), fine_yaw(v->yaw == n64_yaw_i),
		screen_width(v->screen_width), screen_height(v->screen_height),
		half_screen_width(v->half_screen_width), half_screen_height(v->half_screen_height),
		world_to_screen_x(v->world_to_screen_x), world_to_screen_y(v->world_to_screen_y),
		dtanpitch(v->dtanpitch), yaw(v->yaw), origin(v->origin),
		left_edge(v->left_edge), right_edge(v->right_edge)
	{
		const float r = (float) n64_fog_reach();
		fog_d2 = r * r;
	}
	~vis_hot()	// the counters, for the overlay
	{
		for (int k = 0; k < 5; k++) n64_vis_us[k] += (uint32_t) ((uint64_t) ticks[k] * 8 / 375);
		for (int k = 0; k < 2; k++) n64_vis_n[k] += n[k];
	}
	vis_hot(const vis_hot &) = delete;
};
// The block and the frames can still land on the map's arrays, which are
// wherever the heap put them (simulated: 11 to 15 ms for the same view). So the
// pass's place on the stack is chosen from the arrays' real addresses: the
// stretch of the data cache they use least. The answers don't depend on it.
// 0 where it falls (draw test VIS OLD), 1 chosen, 2 the worst place (VIS BAD)
extern "C" { int n64_vis_place = 1; uint16_t n64_vis_at[6]; }	// (at: cache lines, for the overlay)
enum { VIS_LINES = 512, VIS_DEPTH = 170 };	// (8 KB of 16-byte lines; how many below the start to keep clear: 170 measured faster than 60 or 110, Ares)
struct vis_span { const void *p; uint32_t bytes, uses; };	// (uses: roughly a frame's reads, Survival maps)
static void __attribute__((noinline, cold)) vis_choose_lines(const vis_span *s, int n, int *best, int *worst)
{
	uint32_t w[VIS_LINES] = {};
	for (; n > 0; n--, s++) {
		if (!s->bytes) continue;
		const uint32_t a = (uintptr_t) s->p >> 4, lines = (((uintptr_t) s->p + s->bytes - 1) >> 4) - a + 1;
		for (uint32_t i = 0; i < lines; i++) w[(a + i) % VIS_LINES] += s->uses * 16 / lines;
	}
	uint32_t sum = 0, lo, hi;	// (of the lines just below r, the stack growing down)
	for (int i = 0; i < VIS_DEPTH; i++) sum += w[VIS_LINES - 1 - i];
	lo = hi = sum; *best = *worst = 0;
	for (int r = 1; r < VIS_LINES; r++) {
		sum += w[r - 1]; sum -= w[(r - 1 - VIS_DEPTH + VIS_LINES) % VIS_LINES];
		if (sum < lo) { lo = sum; *best = r; }
		if (sum > hi) { hi = sum; *worst = r; }
	}
}
// how far down from sp to start the pass, bytes (under 8 KB). Chosen again only
// when one of the arrays has moved or changed size (a new level)
uint32_t RenderVisTreeClass::vis_stack_pad(uintptr_t sp)
{
	const uint32_t np = dynamic_world->polygon_count, nl = dynamic_world->line_count;
	const vis_span s[] = {
		{ automap_lines, (nl + 7) / 8, 1000 }, { automap_polygons, (np + 7) / 8, 1000 },
		{ g_vis_xy.data(), (uint32_t) (g_vis_xy.size() * sizeof(world_point2d)), 3000 },
		{ render_flags, np * 2, 1300 }, { render_flags, (uint32_t) dynamic_world->side_count * 2, 1000 },
		{ g_vis_polys.data(), (uint32_t) (g_vis_polys.size() * sizeof(vis_poly)), 1700 },
		{ map_lines, nl * (uint32_t) sizeof(line_data), 1000 }, { map_polygons, np * (uint32_t) sizeof(polygon_data), 2000 },
		{ &*Nodes.begin(), 504, 2500 },	// (the first block of nodes: every ray starts there)
		{ this, sizeof *this, 1500 }, { PolygonQueue.data(), 128, 300 } };
	enum { SPANS = sizeof s / sizeof s[0] };
	static vis_span chosen_for[SPANS];
	static int best, worst;
	if (memcmp(chosen_for, s, sizeof s)) {
		memcpy(chosen_for, s, sizeof s);
		vis_choose_lines(s, SPANS, &best, &worst);
	}
	const uint32_t pad = n64_vis_place ? (((sp >> 4) - (n64_vis_place == 2 ? worst : best)) % VIS_LINES) * 16 : 0;
	const uintptr_t at[6] = { sp - pad, (uintptr_t) s[5].p, (uintptr_t) s[2].p, (uintptr_t) s[3].p, (uintptr_t) s[0].p, (uintptr_t) s[8].p };
	for (int k = 0; k < 6; k++) n64_vis_at[k] = (at[k] >> 4) % VIS_LINES;
	return pad;
}
// from here on, the pass's functions take these from the block
#undef render_flags
#define render_flags (h->flags)
#undef automap_polygons
#define automap_polygons (h->seen_polygons)
#undef automap_lines
#define automap_lines (h->seen_lines)
#undef N64_TRANSFORM
#define N64_TRANSFORM(pt, org, theta, fl) \
	(h->fine_yaw ? n64_transform_by((pt), (org), (fl), h->yaw_c, h->yaw_s) : transform_overflow_point2d((pt), (org), (theta), (fl)))
#define overflow_short_to_long_2d n64_overflow_to_long
#define VIS_HOT , h
#define VIS_VIEW vis_hot *const view = h
// (the CPU's counter read in place, not n64_ticks_us: that call, twice a step,
// could land on the pass's own lines in the instruction cache)
struct N64VisTimer {
	vis_hot *h; int k; uint32_t t0;
	N64VisTimer(vis_hot *h_, int k_) : h(h_), k(k_), t0(h_->timed ? C0_COUNT() : 0) {}
	~N64VisTimer() { if (h->timed) h->ticks[k] += C0_COUNT() - t0; }
};
#define N64_VIS(k) N64VisTimer n64_vis_timer_(h, k)
#else
#define N64_VIS(k)
#define VIS_CODE
#define VIS_HOT
#define VIS_VIEW
#endif


// LP: "recommended" sizes of stuff in growable lists
#define POLYGON_QUEUE_SIZE 256
#define MAXIMUM_NODES 512
#define MAXIMUM_LINE_CLIPS 256
#define MAXIMUM_ENDPOINT_CLIPS 128
#define MAXIMUM_CLIPPING_WINDOWS 192



enum /* cast_render_ray() flags */
{
	_split_render_ray= 0x8000
};


enum /* cast_render_ray(), next_polygon_along_line() biases */
{
	_no_bias, /* will split at the given endpoint or travel clockwise otherwise */
	_clockwise_bias, /* cross the line clockwise from this endpoint */
	_counterclockwise_bias /* cross the line counterclockwise from this endpoint */
};


// Turned a preprocessor macro into an inline function
inline void INITIALIZE_NODE(node_data *node, short node_polygon_index, uint16 node_flags,
	node_data *node_parent, node_data **node_reference)
{
	node->flags= node_flags;
	node->polygon_index= node_polygon_index;
	node->clipping_endpoint_count= 0;
	node->clipping_line_count= 0;
	node->parent= node_parent;
	node->reference= node_reference;
	node->siblings= NULL;
	node->children= NULL;
	node->PS_Greater = NULL;
	node->PS_Less = NULL;
	node->PS_Shared = NULL;
	// LP addition above: polygon-sort tree data
}


// Inits everything
RenderVisTreeClass::RenderVisTreeClass():
	view(NULL), mark_as_explored(false), add_to_automap(true)
{
	PolygonQueue.reserve(POLYGON_QUEUE_SIZE);
	EndpointClips.reserve(MAXIMUM_ENDPOINT_CLIPS);
	LineClips.reserve(MAXIMUM_LINE_CLIPS);
	ClippingWindows.reserve(MAXIMUM_CLIPPING_WINDOWS);
#ifdef A1_N64
	// the deque's list of its blocks grown now, to stay where it is: grown in
	// play, it was left in the middle of a level's memory (n64_forget)
	Nodes.resize(1000);
	Nodes.clear(); Nodes.shrink_to_fit();
#endif
}


// Resizes all the objects defined inside
void RenderVisTreeClass::Resize(size_t NumEndpoints, size_t NumLines)
{
	endpoint_x_coordinates.resize(NumEndpoints);
	line_clip_indexes.resize(NumLines);
#ifdef A1_N64
	first_nodes.reserve(std::max<size_t>(MAXIMUM_POLYGONS_PER_MAP, n64_map_max_count(3)));	// (the biggest level's, so it's never made again)
#endif
}

// Add a polygon to the polygon queue
VIS_CODE void RenderVisTreeClass::PUSH_POLYGON_INDEX(short polygon_index VIS_HOT_ARG)
{
#ifdef A1_N64
	h->n[1]++;
#endif
	if (!TEST_RENDER_FLAG(polygon_index, _polygon_is_visible))
	{
		// Grow the list only if necessary
		if (polygon_queue_size < PolygonQueue.size())
			PolygonQueue[polygon_queue_size]= polygon_index;
		else
			PolygonQueue.push_back(polygon_index);
		polygon_queue_size++;
		
		// polygon_queue[polygon_queue_size++]= polygon_index;
		SET_RENDER_FLAG(polygon_index, _polygon_is_visible);
	}
}

#ifdef A1_N64
// (going through the openings instead of along rays: further down)
extern "C" { extern int n64_vis_openings; }
// one side of the narrowed view: its direction, the corner that set it (NONE:
// the screen's edge), and whether that corner still has to clip (it does at
// the first polygon that reaches past it, as a ray's endpoint clip)
struct vis_side { int32 x, y; short corner; bool pending; };
static bool vis_inside(const vis_hot *h, short polygon_index);
#endif

// Main routine
#ifdef A1_N64
VIS_CODE void RenderVisTreeClass::build_render_tree()
{
	vis_pack_update();	// (first: the pass's block takes its arrays' addresses)
	uint32_t pad = 0;
	if (add_to_automap) {	// (the view's tree; not the exploration check's, which would have it chosen again each time)
		uintptr_t sp;
		asm volatile("move %0, $sp" : "=r"(sp));
		pad = vis_stack_pad(sp - 16);
	}
	void *const p = __builtin_alloca(pad + 16);
	asm volatile("" : : "r"(p) : "memory");	// (kept, though nothing uses it)
	build_render_tree_here();
	asm volatile("" : : "r"(p) : "memory");	// (and the call not made a jump, which would give the space back first)
}
VIS_CODE __attribute__((noinline)) void RenderVisTreeClass::build_render_tree_here()
#else
void RenderVisTreeClass::build_render_tree()
#endif
{
	assert(view);	// Idiot-proofing
#ifdef A1_N64
	const uint32_t t0 = C0_COUNT();
	vis_hot hot(view), *const h = &hot;
	h->add_to_automap = add_to_automap; h->mark_as_explored = mark_as_explored;
	if (h->timed) h->ticks[4] = C0_COUNT() - t0;	// (this setup belongs to the whole pass's time)
#endif
	N64_VIS(4);
	{
	N64_VIS(0);
	/* initialize the queue where we remember polygons we need to fire at */
	initialize_polygon_queue();

	/* initialize our node list to contain the root, etc. */
	initialize_render_tree();
	
	/* reset clipping buffers */
	initialize_clip_data();
	}
	VIS_VIEW;
#ifdef A1_N64
	if (n64_vis_openings && vis_inside(h, Nodes.front().polygon_index))
	{
		N64_VIS(1);
		follow_openings(&Nodes.front(), vis_side{ view->left_edge.i, view->left_edge.j, NONE, false },
			vis_side{ view->right_edge.i, view->right_edge.j, NONE, false }, 0, h);
		return;
	}
#endif
	{
	N64_VIS(1);
	cast_render_ray(&view->left_edge, NONE, &Nodes.front(), _counterclockwise_bias VIS_HOT);
	cast_render_ray(&view->right_edge, NONE, &Nodes.front(), _clockwise_bias VIS_HOT);
	}
	
	/* pull polygons off the queue, fire at all their new endpoints, building the tree as we go */
	while (polygon_queue_size)
	{
		short vertex_index;
		short polygon_index= PolygonQueue[--polygon_queue_size];
		polygon_data *polygon= get_polygon_data(polygon_index);
		
		assert(!POLYGON_IS_DETACHED(polygon));
		
		for (vertex_index=0;vertex_index<polygon->vertex_count;++vertex_index)
		{
			short endpoint_index= polygon->endpoint_indexes[vertex_index];
			endpoint_data *endpoint= get_endpoint_data(endpoint_index);
			
			if (!TEST_RENDER_FLAG(endpoint_index, _endpoint_has_been_visited))
			{
				// LP change: move toward correct handling of long distances
				long_vector2d _vector;
				
				/* transform all visited endpoints */
				endpoint->transformed= endpoint->vertex;
				N64_TRANSFORM(&endpoint->transformed, &view->origin, view->yaw, &endpoint->flags);

				/* calculate an outbound vector to this endpoint */
				// LP: changed to do long distance correctly.	
				_vector.i= int32(endpoint->vertex.x)-int32(view->origin.x);
				_vector.j= int32(endpoint->vertex.y)-int32(view->origin.y);
				
				// LP change: compose a true transformed point to replace endpoint->transformed,
				// and use it in the upcoming code
				long_vector2d transformed_endpoint;
				overflow_short_to_long_2d(endpoint->transformed,endpoint->flags,transformed_endpoint);
				
				if (transformed_endpoint.i>0)
				{
					int32 x= view->half_screen_width + (transformed_endpoint.j*view->world_to_screen_x)/transformed_endpoint.i;
					
					endpoint_x_coordinates[endpoint_index]= static_cast<int16>(PIN(x, INT16_MIN, INT16_MAX));
					SET_RENDER_FLAG(endpoint_index, _endpoint_has_been_transformed);
				}
				
				/* do two cross products to determine whether this endpoint is in our view cone or not
					(we don’t have to cast at points outside the cone) */
				if ((view->right_edge.i*_vector.j - view->right_edge.j*_vector.i)<=0 && (view->left_edge.i*_vector.j - view->left_edge.j*_vector.i)>=0)
				{
					N64_VIS(1);
#ifdef A1_N64
					h->n[0]++;
#endif
					cast_render_ray(&_vector, ENDPOINT_IS_TRANSPARENT(endpoint) ? NONE : endpoint_index, &Nodes.front(), _no_bias VIS_HOT);
				}
				
				SET_RENDER_FLAG(endpoint_index, _endpoint_has_been_visited);
			}
		}
	}
}

/* ---------- building the render tree */

// The node for going from parent into polygon_index: the one there is, or a new one
inline __attribute__((always_inline)) node_data *RenderVisTreeClass::child_node(node_data *parent, short polygon_index)
{
	node_data **node_reference, *node;
	
	/* find the old node referencing this polygon transition or build one */
	for (node_reference= &parent->children;
			*node_reference && (*node_reference)->polygon_index!=polygon_index;
			node_reference= &(*node_reference)->siblings)
		;
	node= *node_reference;
	if (!node)
	{
		// LP change: using growable list
		// Contents get swapped when the length starts to exceed the capacity.
		// When they are not NULL,
		// "parent", "siblings" and "children" are pointers to members,
		// "reference" is a pointer to a member with an offset.
		// Cast the pointers to whatever size of integer the system uses.
#ifndef A1_N64
		size_t Length = Nodes.size();
#endif
		
		node = &Nodes.emplace_back();
		
		*node_reference= node;
		INITIALIZE_NODE(node, polygon_index, 0, parent, node_reference);
		
#ifdef A1_N64
		// (the first node of each polygon, by its number: the search tree gave the same one)
		if (node_data *&first = first_nodes[polygon_index])
		{
			node->PS_Shared = first->PS_Shared;
			first->PS_Shared = node;
		}
		else first = node;
#else
		// Place new node in tree if it has gotten rooted
		if (Length > 0)
		{
			node_data *CurrNode = &Nodes.front();
		while(true)
		{
			int32 PolyDiff = int32(polygon_index) - int32(CurrNode->polygon_index);
			if (PolyDiff > 0)
			{
				node_data *NextNode = CurrNode->PS_Greater;
				if (NextNode)
					// Advance
					CurrNode = NextNode;
				else
				{
					// Attach to end
					CurrNode->PS_Greater = node;
					break;
				}
			}
			else if (PolyDiff < 0)
			{
				node_data *NextNode = CurrNode->PS_Less;
				if (NextNode)
					// Advance
					CurrNode = NextNode;
				else
				{
					// Attach to end
					CurrNode->PS_Less = node;
					break;
				}
			}
			else // Equal
			{
				node_data *NextNode = CurrNode->PS_Shared;
				if (NextNode)
					// Splice node into shared-polygon chain
					node->PS_Shared = NextNode;
				CurrNode->PS_Shared = node;
				break;
			}
		}
		}
#endif
	}
	return node;
}

inline __attribute__((always_inline)) void RenderVisTreeClass::add_line_clip(node_data *node, short clipping_line_index, uint16 clip_flags VIS_HOT_ARG)
{
	/* update the line clipping information, if necessary, for this node (don’t add
		duplicates */
	if (clipping_line_index!=NONE)
	{
		short i;
		
		if (!TEST_RENDER_FLAG(clipping_line_index, _line_has_clip_data))
			calculate_line_clipping_information(clipping_line_index, clip_flags VIS_HOT);
		clipping_line_index= line_clip_indexes[clipping_line_index];
		
		for (i=0;
				i<node->clipping_line_count&&node->clipping_lines[i]!=clipping_line_index;
				++i)
			;
		if (i==node->clipping_line_count)
		{
			assert(node->clipping_line_count<MAXIMUM_CLIPPING_LINES_PER_NODE);
			node->clipping_lines[node->clipping_line_count++]= clipping_line_index;
		}
	}
}

// LP change: make it better able to do long-distance views
// Using parent index instead of pointer to avoid stale-pointer bug
VIS_CODE void RenderVisTreeClass::cast_render_ray(
	long_vector2d *_vector, // world_vector2d *vector,
	short endpoint_index,
	node_data* parent,
	short bias VIS_HOT_ARG) /* _clockwise or _counterclockwise for walking endpoints */
{
	VIS_VIEW;
	short polygon_index= parent->polygon_index;
	bool add_endpoint_clip_to_next_clippable_poly = false;
	
	do
	{
		short clipping_endpoint_index= endpoint_index;
		short clipping_line_index;
		uint16 clip_flags= next_polygon_along_line(&polygon_index, &view->origin, _vector, &clipping_endpoint_index, &clipping_line_index, bias VIS_HOT);
		
		if (polygon_index==NONE)
		{
			if (clip_flags&_split_render_ray)
			{
				cast_render_ray(_vector, endpoint_index, parent, _clockwise_bias VIS_HOT);
				cast_render_ray(_vector, endpoint_index, parent, _counterclockwise_bias VIS_HOT);
			}
		}
		else
		{
			node_data *node= child_node(parent, polygon_index);
			add_line_clip(node, clipping_line_index, clip_flags VIS_HOT);
			
			if (clipping_endpoint_index != NONE) // if we're targeting an opaque endpoint and we just hit it
				add_endpoint_clip_to_next_clippable_poly = true;
			
			/* update endpoint clipping information for this node if we have a valid endpoint with clip */
			if (add_endpoint_clip_to_next_clippable_poly && (clip_flags&(_clip_left|_clip_right)))
			{
				clipping_endpoint_index = calculate_endpoint_clipping_information(endpoint_index, clip_flags VIS_HOT);
				
				// Be sure it's valid
				if (clipping_endpoint_index != NONE)
				{
					if (node->clipping_endpoint_count<MAXIMUM_CLIPPING_ENDPOINTS_PER_NODE)
						node->clipping_endpoints[node->clipping_endpoint_count++]= clipping_endpoint_index;
				}
				
				// Don't add the clip more than once (child nodes implicitly use their parent's clips)
				add_endpoint_clip_to_next_clippable_poly = false;
				endpoint_index = NONE;
			}
			
			parent= node;
		}
	}
	while (polygon_index!=NONE);
}

#ifdef A1_N64
// The same tree, by going once through each opening instead of along a ray to
// every corner (draw test RAYS): 157 steps where the rays took 1198, 5.3 ms
// where they took 10.8 on the console (Survival's slow corner). The view starts as the whole cone and each opening
// narrows it to what shows through; one left with nothing isn't entered.
// On the PC the nodes, their clips, the polygons and the walls were the rays'
// in all but 20 of 752,000 views, doors at random heights (not looked into).
extern "C" { int n64_vis_openings = 1; }
enum { VIS_MAX_DEPTH = 64 };	// (the deepest seen was 32; it's the stack that needs a limit)
static inline int64_t vis_cross(int32 ax, int32 ay, int32 bx, int32 by)	// above 0: b is to the right of a
{
	return int64_t(ax) * by - int64_t(ay) * bx;
}
// is the viewer strictly inside the polygon? On one of its lines (or a little
// outside) that line has no width to look through: the rays are used then
static VIS_CODE bool vis_inside(const vis_hot *h, short polygon_index)
{
	const vis_poly *p = h->polys + polygon_index;
	const world_point2d *a = h->xy + p->c[p->vertex_count - 1].endpoint;
	for (int k = 0; k < p->vertex_count; k++) {
		const world_point2d *b = h->xy + p->c[k].endpoint;
		if (vis_cross(int32(a->x) - h->origin.x, int32(a->y) - h->origin.y, int32(b->x) - h->origin.x, int32(b->y) - h->origin.y) <= 0) return false;
		a = b;
	}
	return true;
}
// does the polygon reach past the corner of this side (step 1: the left one,
// -1: the right one), so that the corner has to clip it?
static inline bool vis_reaches_past(const vis_hot *h, const vis_poly *p, const vis_side &s, int step)
{
	const int n = p->vertex_count;
	int k = 0;
	while (k < n && p->c[k].endpoint != s.corner) k++;
	if (k == n) return true;
	k += step;
	const world_point2d *v = h->xy + p->c[k < 0 ? n - 1 : k == n ? 0 : k].endpoint;
	return vis_cross(int32(v->x) - h->origin.x, int32(v->y) - h->origin.y, s.x, s.y) * step >= 0;
}

VIS_CODE void RenderVisTreeClass::follow_openings(node_data *node, vis_side left, vis_side right, int depth, vis_hot *h)
{
	const short polygon_index= node->polygon_index;
	const vis_poly *const p= h->polys + polygon_index;
	polygon_data *const polygon= get_polygon_data(polygon_index);
	const int count= p->vertex_count;

	h->n[1]++;
	if (h->add_to_automap) ADD_POLYGON_TO_AUTOMAP(polygon_index);
	if (h->mark_as_explored && polygon->type == _polygon_must_be_explored)
		polygon->type = _polygon_is_normal;
	if (!TEST_RENDER_FLAG(polygon_index, _polygon_is_visible))
	{
		SET_RENDER_FLAG(polygon_index, _polygon_is_visible);
		assert(!POLYGON_IS_DETACHED(polygon));
		for (int k= 0; k<count; k++) transform_endpoint(p->c[k].endpoint, h);
	}

	for (int k= 0; k<2; k++)
	{
		vis_side &s= k ? right : left;
		if (!s.pending || !vis_reaches_past(h, p, s, k ? -1 : 1)) continue;
		s.pending= false;
		const short clip= calculate_endpoint_clipping_information(s.corner, k ? _clip_right : _clip_left, h);
		if (clip!=NONE && node->clipping_endpoint_count<MAXIMUM_CLIPPING_ENDPOINTS_PER_NODE)
			node->clipping_endpoints[node->clipping_endpoint_count++]= clip;
	}

	short b_index= p->c[0].endpoint;
	int32 bx= int32(h->xy[b_index].x) - h->origin.x, by= int32(h->xy[b_index].y) - h->origin.y;
	for (int k= 0; k<count; k++)
	{
		// (clockwise: seen from inside, a is the line's left end)
		const short a_index= b_index;
		const int32 ax= bx, ay= by;
		b_index= p->c[k+1==count ? 0 : k+1].endpoint;
		bx= int32(h->xy[b_index].x) - h->origin.x, by= int32(h->xy[b_index].y) - h->origin.y;
		if (vis_cross(ax, ay, bx, by)<=0) continue;	// from behind, or edge on

		// does any of it show, and does it narrow the view?
		const int64_t past_left= vis_cross(left.x, left.y, ax, ay), past_right= vis_cross(bx, by, right.x, right.y);
		if (past_left>0 && vis_cross(ax, ay, right.x, right.y)<=0) continue;
		if ((past_right>0 || past_left<=0) && vis_cross(left.x, left.y, bx, by)<=0) continue;

		const short line_index= VIS_POLY_LINE(p, polygon, k), side_index= VIS_POLY_SIDE(p, polygon, k), next= p->c[k].adjacent;
		line_data *const line= get_line_data(line_index);
		if (h->add_to_automap) ADD_LINE_TO_AUTOMAP(line_index);
		if (side_index!=NONE) SET_RENDER_FLAG(side_index, _side_is_visible);
		if (next==NONE || !LINE_IS_TRANSPARENT(line) || depth>=VIS_MAX_DEPTH) continue;
		if (h->fog_d2>0 && vis_line_beyond((const world_point2d *) &h->origin, h->xy + line->endpoint_indexes[0], h->xy + line->endpoint_indexes[1], h->fog_d2))
			continue;	// beyond the fog: as a wall

		// a corner sets a side when it's inside the view, or in line with the
		// side: a see-through corner never clips, so a solid one behind it must
		vis_side l= left, r= right;
		if (past_left>0 || (past_left==0 && !left.pending && a_index!=left.corner && !ENDPOINT_IS_TRANSPARENT(get_endpoint_data(a_index)) && int64_t(ax)*left.x + int64_t(ay)*left.y>0))
			l= { ax, ay, a_index, !ENDPOINT_IS_TRANSPARENT(get_endpoint_data(a_index)) };
		if (past_right>0 || (past_right==0 && !right.pending && b_index!=right.corner && !ENDPOINT_IS_TRANSPARENT(get_endpoint_data(b_index)) && int64_t(bx)*right.x + int64_t(by)*right.y>0))
			r= { bx, by, b_index, !ENDPOINT_IS_TRANSPARENT(get_endpoint_data(b_index)) };

		// a change of height clips up or down (as next_polygon_along_line)
		const polygon_data *const next_polygon= get_polygon_data(next);
		uint16 clip_flags= 0;
		if (line->highest_adjacent_floor>next_polygon->floor_height || line->highest_adjacent_floor>polygon->floor_height) clip_flags|= _clip_down;
		if (line->lowest_adjacent_ceiling<next_polygon->ceiling_height || line->lowest_adjacent_ceiling<polygon->ceiling_height) clip_flags|= _clip_up;

		node_data *const child= child_node(node, next);
		add_line_clip(child, clip_flags ? line_index : NONE, clip_flags, h);
		follow_openings(child, l, r, depth+1, h);
	}
}

// a corner's place in the view and on the screen, once a frame (what the
// rays' loop in build_render_tree_here does before it casts at one)
VIS_CODE void RenderVisTreeClass::transform_endpoint(short endpoint_index, vis_hot *h)
{
	VIS_VIEW;
	if (TEST_RENDER_FLAG(endpoint_index, _endpoint_has_been_visited)) return;
	SET_RENDER_FLAG(endpoint_index, _endpoint_has_been_visited);
	endpoint_data *endpoint= get_endpoint_data(endpoint_index);
	endpoint->transformed= endpoint->vertex;
	N64_TRANSFORM(&endpoint->transformed, &view->origin, view->yaw, &endpoint->flags);
	long_vector2d transformed_endpoint;
	overflow_short_to_long_2d(endpoint->transformed,endpoint->flags,transformed_endpoint);
	if (transformed_endpoint.i>0)
	{
		int32 x= view->half_screen_width + (transformed_endpoint.j*view->world_to_screen_x)/transformed_endpoint.i;
		endpoint_x_coordinates[endpoint_index]= static_cast<int16>(PIN(x, INT16_MIN, INT16_MAX));
		SET_RENDER_FLAG(endpoint_index, _endpoint_has_been_transformed);
	}
}
#endif

VIS_CODE void RenderVisTreeClass::initialize_polygon_queue()
{
	polygon_queue_size= 0;
}


// LP change: make it better able to do long-distance views
VIS_CODE uint16 RenderVisTreeClass::next_polygon_along_line(
	short *polygon_index,
	world_point2d *origin, /* not necessairly in polygon_index */
	long_vector2d *_vector, // world_vector2d *vector,
	short *clipping_endpoint_index, /* if non-NONE on entry this is the solid endpoint we’re shooting for */
	short *clipping_line_index, /* NONE on exit if this polygon transition wasn’t accross an elevation line */
	short bias VIS_HOT_ARG)
{
	N64_VIS(2);
	VIS_VIEW;
	polygon_data *polygon= get_polygon_data(*polygon_index);	// (on the N64: only for its type, and after the loop)
#ifdef A1_N64
	const vis_poly *vp= h->polys + *polygon_index;
#define VIS_POLY_COUNT vp->vertex_count
#define VIS_ENDPOINT(k) vp->c[k].endpoint
#define VIS_ADJACENT(k) vp->c[k].adjacent
#define VIS_LINE(k) VIS_POLY_LINE(vp, polygon, k)
#define VIS_SIDE(k) VIS_POLY_SIDE(vp, polygon, k)
#define VIS_VERTEX(e) (h->xy + (e))
	const bool add_to_automap= h->add_to_automap, mark_as_explored= h->mark_as_explored;
#else
#define VIS_POLY_COUNT polygon->vertex_count
#define VIS_ENDPOINT(k) polygon->endpoint_indexes[k]
#define VIS_ADJACENT(k) polygon->adjacent_polygon_indexes[k]
#define VIS_LINE(k) polygon->line_indexes[k]
#define VIS_SIDE(k) polygon->side_indexes[k]
#define VIS_VERTEX(e) (&get_endpoint_data(e)->vertex)
#endif
	short next_polygon_index, crossed_line_index, crossed_side_index;
	bool passed_through_solid_vertex= false;
	short vertex_index, vertex_delta;
	uint16 clip_flags= 0;
	short state;

	if (add_to_automap) ADD_POLYGON_TO_AUTOMAP(*polygon_index);
	if (mark_as_explored && polygon->type == _polygon_must_be_explored)
        polygon->type = _polygon_is_normal;
	PUSH_POLYGON_INDEX(*polygon_index VIS_HOT);

	state= _looking_for_first_nonzero_vertex;
	vertex_index= 0, vertex_delta= 1; /* start searching clockwise from vertex zero */
	// LP change: added test for looping around:
	// will remember the first vertex examined when the state has changed
	short initial_vertex_index = vertex_index;
	bool changed_state = true;
	do
	{
		// Jump out of loop?
		if (changed_state)
			changed_state = false;
		else if (vertex_index == initial_vertex_index)
		{
			// Attempt to idiot-proof it by returning nothing
			next_polygon_index = NONE;
			crossed_line_index = NONE;
			crossed_side_index = NONE;
			break;
		}
			
		short endpoint_index= VIS_ENDPOINT(vertex_index);
		const world_point2d *vertex= VIS_VERTEX(endpoint_index);
		// LP change to make it more long-distance-friendly
		vis_cross_t cross_product= vis_cross_t(int32(vertex->x)-int32(origin->x))*_vector->j - vis_cross_t(int32(vertex->y)-int32(origin->y))*_vector->i;
		
//		dprintf("p#%d, e#%d:#%d, SGN(cp)=#%d, state=#%d", *polygon_index, vertex_index, polygon->endpoint_indexes[vertex_index], SGN(cross_product), state);
		if (cross_product < 0)
		{
		    switch (state)
		    {
			case _looking_for_first_nonzero_vertex:
			    /* search counterclockwise for transition (right to left) */
			    state= _looking_counterclockwise_for_left_vertex;
			    vertex_delta= -1;
			    // LP change: resetting loop test
			    initial_vertex_index = vertex_index;
			    changed_state = true;
			    break;

			case _looking_clockwise_for_right_vertex: /* found the transition we were looking for */
			{
			    short i= WRAP_LOW(vertex_index, VIS_POLY_COUNT-1);
			    next_polygon_index= VIS_ADJACENT(i);
			    crossed_line_index= VIS_LINE(i);
			    crossed_side_index= VIS_SIDE(i);
			}
			case _looking_for_next_nonzero_vertex: /* next_polygon_index already set */
			    state= NONE;
			    break;
		    }
		} else if (cross_product > 0)
		{
		    switch (state)
		    {
			case _looking_for_first_nonzero_vertex:
			    /* search clockwise for transition (left to right) */
			    state= _looking_clockwise_for_right_vertex;
			    // LP change: resetting loop test
			    initial_vertex_index = vertex_index;
			    changed_state = true;
			    break;

			case _looking_counterclockwise_for_left_vertex: /* found the transition we were looking for */
			    next_polygon_index= VIS_ADJACENT(vertex_index);
			    crossed_line_index= VIS_LINE(vertex_index);
			    crossed_side_index= VIS_SIDE(vertex_index);
			case _looking_for_next_nonzero_vertex: /* next_polygon_index already set */
			    state= NONE;
			    break;
		    }
		} else
		{
		    if (state!=_looking_for_first_nonzero_vertex)
		    {
			if (endpoint_index==*clipping_endpoint_index) passed_through_solid_vertex= true;

			/* if we think we know what’s on the other side of this zero (these zeros)
			change the state: if we don’t find what we’re looking for then the polygon
			is entirely on one side of the line or the other (except for this vertex),
			in any case we need to call decide_where_vertex_leads() to find out what’s
			on the other side of this vertex */
			switch (state)
			{
			    case _looking_clockwise_for_right_vertex:
			    case _looking_counterclockwise_for_left_vertex:
				next_polygon_index= *polygon_index;
				clip_flags|= decide_where_vertex_leads(&next_polygon_index, &crossed_line_index, &crossed_side_index,
					   vertex_index, origin, _vector, clip_flags, bias VIS_HOT);
				state= _looking_for_next_nonzero_vertex;
				// LP change: resetting loop test
				initial_vertex_index = vertex_index;
				changed_state = true;
				break;
			}
		    }
		}
		/* adjust vertex_index (clockwise or counterclockwise, depending on vertex_delta) */
		vertex_index= (vertex_delta<0) ? WRAP_LOW(vertex_index, VIS_POLY_COUNT-1) :
			WRAP_HIGH(vertex_index, VIS_POLY_COUNT-1);
	}
	while (state!=NONE);

//	dprintf("exiting, cli=#%d, npi=#%d", crossed_line_index, next_polygon_index);

	/* if we didn’t pass through the solid vertex we were aiming for, set clipping_endpoint_index to NONE,
		we assume the line we passed through doesn’t clip, and set clipping_line_index to NONE
		(this will be corrected in a few moments if we chose poorly) */
	if (!passed_through_solid_vertex) *clipping_endpoint_index= NONE;
	*clipping_line_index= NONE;
	
	if (crossed_line_index!=NONE)
	{
		line_data *line= get_line_data(crossed_line_index);

		/* add the line we crossed to the automap */
		if (add_to_automap) ADD_LINE_TO_AUTOMAP(crossed_line_index);

		/* if the line has a side facing this polygon, mark the side as visible */
		if (crossed_side_index!=NONE) SET_RENDER_FLAG(crossed_side_index, _side_is_visible);

		/* if this line is transparent we need to check for a change in elevation for clipping,
			if it’s not transparent then we can’t pass through it */
		// LP change: added test for there being a polygon on the other side
#ifdef A1_N64
		if (h->fog_d2 > 0 && next_polygon_index != NONE &&
			vis_line_beyond(&view->origin, VIS_VERTEX(line->endpoint_indexes[0]), VIS_VERTEX(line->endpoint_indexes[1]), h->fog_d2))
			next_polygon_index= NONE;	// beyond the fog: as a wall
#endif
		if (LINE_IS_TRANSPARENT(line) && next_polygon_index != NONE)
		{
			polygon_data *next_polygon= get_polygon_data(next_polygon_index);
			
			if (line->highest_adjacent_floor>next_polygon->floor_height ||
				line->highest_adjacent_floor>polygon->floor_height) clip_flags|= _clip_down; /* next polygon floor is lower */
			if (line->lowest_adjacent_ceiling<next_polygon->ceiling_height ||
				line->lowest_adjacent_ceiling<polygon->ceiling_height) clip_flags|= _clip_up; /* next polygon ceiling is higher */
			if (clip_flags&(_clip_up|_clip_down)) *clipping_line_index= crossed_line_index;
		}
		else
		{
			next_polygon_index= NONE;
		}
	}

	/* tell the caller what polygon we ended up in */
	*polygon_index= next_polygon_index;
	
	return clip_flags;
}

// LP change: make it better able to do long-distance views
VIS_CODE uint16 RenderVisTreeClass::decide_where_vertex_leads(
	short *polygon_index,
	short *line_index,
	short *side_index,
	short endpoint_index_in_polygon_list,
	world_point2d *origin,
	long_vector2d *_vector, // world_vector2d *vector,
	uint16 clip_flags,
	short bias VIS_HOT_ARG)
{
	polygon_data *polygon= get_polygon_data(*polygon_index);
	short endpoint_index= polygon->endpoint_indexes[endpoint_index_in_polygon_list];
	short index;
	
	switch (bias)
	{
		case _no_bias:
//			dprintf("splitting at endpoint #%d", endpoint_index);
			clip_flags|= _split_render_ray;
			*polygon_index= *line_index= *side_index= NONE;
			index= NONE;
			break;
		
		case _clockwise_bias:
			index= endpoint_index_in_polygon_list;
			break;
		
		case _counterclockwise_bias:
			index= WRAP_LOW(endpoint_index_in_polygon_list, polygon->vertex_count-1);
			break;
		
		default:
			// LP change:
			assert(false);
			// halt();
	}
	
	if (index!=NONE)
	{
		line_data *line;
		world_point2d *vertex;
		vis_cross_t cross_product;

		*line_index= polygon->line_indexes[index];
		*side_index= polygon->side_indexes[index];
		*polygon_index= polygon->adjacent_polygon_indexes[index];
		
		line= get_line_data(*line_index);
		if (*polygon_index!=NONE && LINE_IS_TRANSPARENT(line))
		{
			polygon= get_polygon_data(*polygon_index);
			
			/* locate our endpoint in this polygon */
			for (index=0;
					index<polygon->vertex_count && polygon->endpoint_indexes[index]!=endpoint_index;
					++index)
				;
			vassert(index!=polygon->vertex_count, csprintf(temporary, "endpoint #%d not in polygon #%d", endpoint_index, *polygon_index));
	
			switch (bias)
			{
				case _clockwise_bias: index= WRAP_HIGH(index, polygon->vertex_count-1); break;
				case _counterclockwise_bias: index= WRAP_LOW(index, polygon->vertex_count-1); break;
				default:
					assert(false);
					break;
			}
			
			vertex= &get_endpoint_data(polygon->endpoint_indexes[index])->vertex;
			// LP change: made more long-distance-friendly
			cross_product= vis_cross_t(int32(vertex->x)-int32(origin->x))*_vector->j - vis_cross_t(int32(vertex->y)-int32(origin->y))*_vector->i;
			
			if ((bias==_clockwise_bias&&cross_product>=0) || (bias==_counterclockwise_bias&&cross_product<=0))
			{
				/* we’re leaving this endpoint, set clip flag in case it’s solid */
				clip_flags|= (bias==_clockwise_bias) ? _clip_left : _clip_right;
			}
		}

//		dprintf("left endpoint #%d via line #%d to polygon #%d (bias==#%d)", endpoint_index, *line_index, *polygon_index, bias);
	}

	return clip_flags;
}

VIS_CODE void RenderVisTreeClass::initialize_render_tree()
{
	// LP change: using growable list
	Nodes.clear();
	INITIALIZE_NODE(&Nodes.emplace_back(), view->origin_polygon_index, 0, NULL, NULL);
#ifdef A1_N64
	first_nodes.assign(dynamic_world->polygon_count, nullptr);
	first_nodes[view->origin_polygon_index] = &Nodes.front();
#endif
}

/* ---------- initializing and calculating clip data */

VIS_CODE void RenderVisTreeClass::initialize_clip_data()
{
	EndpointClips.resize(NUMBER_OF_INITIAL_ENDPOINT_CLIPS);
	
	/* set two default endpoint clips (left and right sides of screen) */
	{
		endpoint_clip_data *endpoint;
		
		endpoint= &EndpointClips[indexLEFT_SIDE_OF_SCREEN];
		endpoint->flags= _clip_left;
		endpoint->vector = {view->world_to_screen_x, -view->half_screen_width};
		endpoint->x= 0;

		endpoint= &EndpointClips[indexRIGHT_SIDE_OF_SCREEN];
		endpoint->flags= _clip_right;
		// Right clip vector is negated to clip rightward
		endpoint->vector = {-view->world_to_screen_x, -(+view->half_screen_width)};
		endpoint->x= view->screen_width;
	}
	
	LineClips.resize(NUMBER_OF_INITIAL_LINE_CLIPS);

	/* set default line clip (top and bottom of screen) */
	{
		line_clip_data *line= &LineClips[indexTOP_AND_BOTTOM_OF_SCREEN];

		line->flags= _clip_up|_clip_down;
		line->x0 = INT16_MIN;
		line->x1 = INT16_MAX;
		line->top_y = 0;
		line->bottom_y = view->screen_height;
		// Top clip vector is negated to clip upward
		line->top_vector = {-view->world_to_screen_y, -(+view->half_screen_height + view->dtanpitch)}; // {i, k}
		line->bottom_vector = {view->world_to_screen_y, -view->half_screen_height + view->dtanpitch}; // {i, k}
	}

	// LP change:
	ClippingWindows.clear();
}

VIS_CODE void RenderVisTreeClass::calculate_line_clipping_information(
	short line_index,
	uint16 clip_flags VIS_HOT_ARG)
{
	N64_VIS(3);
	VIS_VIEW;
	// LP addition: extend the line-clip list
	line_clip_data* data = &LineClips.emplace_back();
	size_t Length = LineClips.size();
	assert(Length <= 32767);
	assert(Length >= 1);
	size_t LastIndex = Length-1;
	
	line_data *line= get_line_data(line_index);
	// LP change: relabeling p0 and p1 so as not to conflict with later use
	world_point2d p0_orig= get_endpoint_data(line->endpoint_indexes[0])->vertex;
	world_point2d p1_orig= get_endpoint_data(line->endpoint_indexes[1])->vertex;

	/* it’s possible (in fact, likely) that this line’s endpoints have not been transformed yet,
		so we have to do it ourselves */
	// LP change: making the operation long-distance friendly
	uint16 p0_flags = 0, p1_flags = 0;
	N64_TRANSFORM(&p0_orig, &view->origin, view->yaw, &p0_flags);
	N64_TRANSFORM(&p1_orig, &view->origin, view->yaw, &p1_flags);
	
#if old
	// Defining long versions here and copying over
	long_point2d p0, p1;
	long_vector2d *pv0ptr = (long_vector2d*)(&p0), *pv1ptr = (long_vector2d*)(&p1);
	overflow_short_to_long_2d(p0_orig,p0_flags,*pv0ptr);
	overflow_short_to_long_2d(p1_orig,p1_flags,*pv1ptr);
#endif

	long_vector2d v0, v1;
	overflow_short_to_long_2d(p0_orig, p0_flags, v0);
	overflow_short_to_long_2d(p1_orig, p1_flags, v1);

	long_point2d p0{v0.i, v0.j};
	long_point2d p1{v1.i, v1.j};
	
	clip_flags&= _clip_up|_clip_down;	
	assert(clip_flags&(_clip_up|_clip_down));
	assert(!TEST_RENDER_FLAG(line_index, _line_has_clip_data));

	SET_RENDER_FLAG(line_index, _line_has_clip_data);
	line_clip_indexes[line_index]= static_cast<vector<size_t>::value_type>(LastIndex);
	
	data->flags= 0;

	if (p0.x>0 && p1.x>0)
	{
		// LP change:
		long_point2d *p;
		world_distance z;
		int32 transformed_z;
		int32 y, y0, y1;
		int32 x0= view->half_screen_width + (p0.y*view->world_to_screen_x)/p0.x;
		int32 x1= view->half_screen_width + (p1.y*view->world_to_screen_x)/p1.x;
	
		data->x0= (short)PIN(x0, 0, view->screen_width);
		data->x1= (short)PIN(x1, 0, view->screen_width);
		if (data->x1<data->x0) std::swap(data->x0, data->x1);
		if (data->x1>data->x0)
		{
			if (clip_flags&_clip_up)
			{
				/* precalculate z and transformed_z */
				z= line->lowest_adjacent_ceiling-view->origin.z;
				transformed_z= z*view->world_to_screen_y;
				
				/* calculate and clip y0 and y1 (screen y-coordinates of each side of the line) */
				y0= (p0.x>0) ? (view->half_screen_height - transformed_z/p0.x + view->dtanpitch) : 0;
				y1= (p1.x>0) ? (view->half_screen_height - transformed_z/p1.x + view->dtanpitch) : 0;
		
				/* pick the highest (closest to zero) and pin it to the screen */
				if (y0<y1) y= y0, p= &p0; else y= y1, p= &p1;
				y= PIN(y, 0, view->screen_height);
				
				/* if we’re not useless (clipping up off the top of the screen) set up top-clip information) */
				if (y<=0)
				{
					clip_flags&= ~_clip_up;
				}
				else
				{
					data->top_vector.i= - p->x, data->top_vector.j= - z;
					data->top_y= y;
				}
			}
			
			if (clip_flags&_clip_down)
			{
				z= line->highest_adjacent_floor - view->origin.z;
				transformed_z= z*view->world_to_screen_y;
				
				/* calculate and clip y0 and y1 (screen y-coordinates of each side of the line) */
				y0= (p0.x>0) ? (view->half_screen_height - transformed_z/p0.x + view->dtanpitch) : view->screen_height;
				y1= (p1.x>0) ? (view->half_screen_height - transformed_z/p1.x + view->dtanpitch) : view->screen_height;
				
				/* pick the highest (closest to zero screen_height) and pin it to the screen */
				if (y0>y1) y= y0, p= &p0; else y= y1, p= &p1;
				y= PIN(y, 0, view->screen_height);
				
				/* if we’re not useless (clipping up off the bottom of the screen) set up top-clip information) */
				if (y>=view->screen_height)
				{
					clip_flags&= ~_clip_down;
				}
				else
				{
					data->bottom_vector.i= p->x,  data->bottom_vector.j= z;
					data->bottom_y= y;
				}
			}
	
			data->flags= clip_flags;
//			dprintf("line #%d clips %x @ %p", line_index, clip_flags, data);
		}
	}
}

/* we can actually rely on the given endpoint being transformed because we only set clipping
	information for endpoints we’re aiming at, and we transform endpoints before firing at them */
// Returns NONE of it does not have valid clip info
VIS_CODE short RenderVisTreeClass::calculate_endpoint_clipping_information(
	short endpoint_index,
	uint16 clip_flags VIS_HOT_ARG)
{
	N64_VIS(3);
	VIS_VIEW;
	assert(endpoint_index != NONE);
	
	// If this endpoint was not transformed, then don't do anything with it,
	// and indicate that it's not a valid endpoint
	if (!TEST_RENDER_FLAG(endpoint_index, _endpoint_has_been_transformed))
		return NONE;
	
	// LP addition: extend the endpoint-clip list
	endpoint_clip_data* data = &EndpointClips.emplace_back();
	size_t Length = EndpointClips.size();
	assert(Length <= 32767);
	assert(Length >= 1);
	size_t LastIndex = Length-1;

	endpoint_data *endpoint= get_endpoint_data(endpoint_index);
	int32 x;

	assert((clip_flags&(_clip_left|_clip_right))); /* must have a clip flag */
	assert((clip_flags&(_clip_left|_clip_right))!=(_clip_left|_clip_right)); /* but can’t have both */
	assert(!TEST_RENDER_FLAG(endpoint_index, _endpoint_has_clip_data));
	
	// LP change: compose a true transformed point to replace endpoint->transformed,
	// and use it in the upcoming code
	long_vector2d transformed_endpoint;
	overflow_short_to_long_2d(endpoint->transformed,endpoint->flags,transformed_endpoint);
	
	data->flags= clip_flags&(_clip_left|_clip_right);
	switch (data->flags)
	{
		case _clip_left:
			data->vector.i= transformed_endpoint.i;
			data->vector.j= transformed_endpoint.j;
			break;
		case _clip_right: /* negatives so we clip to the correct side */
			data->vector.i= -transformed_endpoint.i;
			data->vector.j= -transformed_endpoint.j;
			break;
	}
	// warn(data->vector.i);
	
	// assert(TEST_RENDER_FLAG(endpoint_index, _endpoint_has_been_transformed));
	x= endpoint_x_coordinates[endpoint_index];

	data->x= (short)PIN(x, 0, view->screen_width);
	
	return (short)LastIndex;
}
