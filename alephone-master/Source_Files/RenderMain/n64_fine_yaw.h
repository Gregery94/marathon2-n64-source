// N64 port: the view's direction with its fraction. The game keeps the
// player's facing in 512 steps a circle (about 0.7 degrees each); its physics
// keeps the fraction too (direction + head_direction). The visibility pass,
// the sprites and the rasterizer rotate the world by this finer angle so a
// slow turn moves the picture smoothly instead of in small jumps.
#pragma once
#ifdef A1_N64
#include "world.h"
#include <math.h>
extern float n64_yaw_a;	// in the game's angle units (0..512), fraction included
extern float n64_yaw_c, n64_yaw_s;	// its cosine and sine
extern int n64_yaw_i;	// the whole-step yaw they belong to (other views keep the tables)
void n64_fine_yaw_set(const struct view_data *view);
float n64_fine_yaw_of(const struct view_data *view);
// (int) floorf(f), for |f| below 2^31, without floorf: a library call, and
// this runs for every point the visibility pass turns (the console's profiler
// had floorf at 1.2% of the CPU)
static inline int32 n64_floor_int(float f)
{
	const int32 i = (int32) f;	// (towards zero: one down if that went up)
	return (float) i > f ? i - 1 : i;
}
// long_to_overflow_short_2d and overflow_short_to_long_2d (world.cpp), the same
// code, in place: as calls they could land on the visibility loop's own lines
// in the instruction cache, and be read again for every point
static inline void n64_long_to_overflow(const long_vector2d &l, world_point2d &w, uint16 &flags)
{
	flags = (flags & 0x00ff) | ((uint16(l.i >> 16) & 0x000f) << 12) | ((uint16(l.j >> 16) & 0x000f) << 8);
	w.x = l.i;
	w.y = l.j;
}
static inline void n64_overflow_to_long(const world_point2d &w, uint16 flags, long_vector2d &l)
{
	uint16 xupper = (flags >> 12) & 0x000f, yupper = (flags >> 8) & 0x000f;
	if (xupper & 0x0008) xupper |= 0xfff0;	// (sign-extend the upper digits)
	if (yupper & 0x0008) yupper |= 0xfff0;
	l.i = (int32(w.x) & 0x0000ffff) | (int32(xupper) << 16);
	l.j = (int32(w.y) & 0x0000ffff) | (int32(yupper) << 16);
}
// transform_overflow_point2d with the finer angle (its cosine and sine given)
static inline world_point2d *n64_transform_by(world_point2d *point, const world_point2d *origin, uint16 *flags, float c, float s)
{
	const float dx = (float) (int32(point->x) - int32(origin->x)), dy = (float) (int32(point->y) - int32(origin->y));
	long_vector2d r;
	r.i = n64_floor_int(dx * c + dy * s);	// (|dx|, |dy| < 65536: well in range)
	r.j = n64_floor_int(dy * c - dx * s);
	n64_long_to_overflow(r, *point, *flags);
	return point;
}
static inline world_point2d *n64_transform_fine(world_point2d *point, const world_point2d *origin, uint16 *flags)
{
	return n64_transform_by(point, origin, flags, n64_yaw_c, n64_yaw_s);
}
#define N64_TRANSFORM(pt, org, theta, fl) \
	((theta) == n64_yaw_i ? n64_transform_fine((pt), (org), (fl)) : transform_overflow_point2d((pt), (org), (theta), (fl)))
#else
#define N64_TRANSFORM(pt, org, theta, fl) transform_overflow_point2d((pt), (org), (theta), (fl))
#endif
