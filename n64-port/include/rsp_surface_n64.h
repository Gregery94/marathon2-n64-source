/* Marathon's own RSP overlay (src/rsp_marathon.S): wall and floor maths and
 * triangle sending on the RSP, built up in steps (docs/RSP_PLAN.md) */
#ifndef RSP_SURFACE_N64_H
#define RSP_SURFACE_N64_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* the overlay's commands, in the order of its command table */
enum { RSP_MARATHON_CMD_NOP = 0, RSP_MARATHON_CMD_FAN4, RSP_MARATHON_CMD_FAN8, RSP_MARATHON_CMD_FAN12,
       RSP_MARATHON_CMD_SET_VIEW, RSP_MARATHON_CMD_SET_DUMP,
       RSP_MARATHON_CMD_WALL4, RSP_MARATHON_CMD_WALL8, RSP_MARATHON_CMD_WALL16 };
extern uint32_t rsp_marathon_ovl;   /* its id, for rspq_write / rdpq_write */

void rsp_surface_init(void);   /* after rdpq_init */
/* the view's numbers for the wall commands (rsp_marathon.S's saved state) */
void rsp_set_view(uint32_t flags, uint32_t hw_ysy, uint32_t max_depth, uint32_t fog_start, uint32_t fog_k, uint32_t fog_kf);
/* where the walls' corner records are copied to for the compare (a physical address; 0 = off) */
void rsp_set_dump(uint32_t phys);

/* The RSP WALLS compare (draw test 12): the result of one frame drawn with the CPU's
 * corners alongside the RSP's, filled in by Rasterizer_N64.cpp, shown by sdl_n64.c.
 * Fields: 0 x, 1 y, 2 rgb, 3 a, 4 s, 5 t, 6 W, 7 1/W. */
typedef struct {
    int state;                   /* 0 nothing, 1 asked for, 2 done, 3 no memory */
    int kind;                    /* what was compared: 1 walls, 2 floors and ceilings */
    int walls, corners;          /* compared */
    int walls_skipped;           /* RSP walls past the buffer */
    int fallbacks;               /* walls the CPU drew itself (header says no) */
    int fb[8];                   /* ... by reason: depth < 16, den 0 / sign change, dmax/dmin > 1024, dmax out of range (P),
                                    x < 0, more than 16 corners, s/t range, other */
    int shifts[2];               /* walls whose s / t came out a whole texture away (the rebase: not an error) */
    uint32_t max_diff[8];        /* biggest difference */
    int over1[8];                /* how many differ by more than 1 */
    uint32_t max_rel[2];         /* W, 1/W: biggest relative difference, in units of 2^-20 */
    int over_rel[2];             /* W, 1/W: differ by more than 1 and by more than 2^-16 relative */
    int worst_wall, worst_corner;   /* the biggest relative difference (of those over 1), or -1 */
    uint32_t worst_cpu[2], worst_rsp[2];   /* W, 1/W of that corner, CPU and RSP */
} n64_wallcmp_t;
extern n64_wallcmp_t n64_wallcmp;

#ifdef __cplusplus
}
#endif

#endif
