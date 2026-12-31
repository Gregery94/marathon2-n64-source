/* Marathon's own RSP overlay (rsp_marathon.S): registered once after rdpq
 * starts; a do-nothing command (step 1 of docs/RSP_PLAN.md) and the triangle
 * fan senders (step 2) */
#include <libdragon.h>
#include "rsp_surface_n64.h"

DEFINE_RSP_UCODE(rsp_marathon);

uint32_t rsp_marathon_ovl;   /* the overlay's id (in the top bits), from rspq_overlay_register */

void rsp_surface_init(void)
{
    rsp_marathon_ovl = rspq_overlay_register(&rsp_marathon);
}

void rsp_set_view(uint32_t flags, uint32_t hw_ysy, uint32_t max_depth, uint32_t fog_start, uint32_t fog_k, uint32_t fog_kf)
{
    rspq_write(rsp_marathon_ovl, RSP_MARATHON_CMD_SET_VIEW, flags, hw_ysy, max_depth, fog_start, fog_k, fog_kf);
}

void rsp_set_dump(uint32_t phys)
{
    rspq_write(rsp_marathon_ovl, RSP_MARATHON_CMD_SET_DUMP, 0, phys);
}
