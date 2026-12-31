# RSP step 3: wall corner maths on the RSP (architect's plan, 2026-12-21, not started)

## Key facts
- Wall corner: den = vi*sx - Wx*vj and N = Wx*oy - sx*ox are exact ints; depth = Wx*|C|/|den| (C fixed per wall). One reciprocal (1/den) per corner; the rest is multiplies. inv_w after rebase = dc/dc_max, W = dc_max/dc.
- rdpq's triangle code uses W only for each triangle's min W; wants s,t s10.5, W and inv_w s16.16 (what fan_pack makes).
- RSP VRCP is a 512-entry table (10 significant bits, ~2^-10): one Newton step needed (r1 = r0*(2 - dc*r0), 32-bit VU) to reach ~2^-18 (<= half of 1/32 texel). The CPU gives each wall an exponent.
- The audio mixer can swap our overlay out between commands: SET_VIEW lives in saved state (RSPQ_BeginSavedState), kept ~32 bytes.

## What moves / stays
- Moves (CI4 walls): corner loop of texture_vertical_polygon, light_at, fog_keep+sqrt, rebase, fan_pack (incl. 1/inv_w), and glow (re-send the same command words after glow's own mode/palette/texture setup: this covers step 5 for walls).
- Stays on CPU: clipping, special_polygon/find_tex/bright_table, mode/bind, autosync flags, control panels (draw_rgba needs corners), sky, flat, wireframe, floors (step 4). CPU builds a per-wall header (den at min/max x, a clz, ~2 divides, ~6 float->int).
- Estimate at the laggiest Survival spot: ~3-5 ms of R saved, 10.4 -> ~10.8-11 fps. Floors (step 4) about as much again. RSP: ~3 us per wall, ~0.3 ms/frame; no RSP limit at 10 fps (could matter near 25-30 fps).

## Commands
- SET_VIEW (per Begin()/view, 6 words): w0 id|fog flag; w1 hw:i16|ysy=hh+dtp:i16; w2 maximum_depth_intensity; w3 fog start; w4 255*2^16/(end-start); w5 2^16/Wx. Saved state also holds dump_ptr.
- WALL4/8/16: 12 header words + 1 per corner (x:i16|y:i16). w0 id|n<<16|shadeless<<21|dump<<22|tri cmd low 16; w1 vi:i16|e:u8|log2(t->w):u8; w2 D0 (den = vi*x + D0); w3 T1, w4 T0 (N = T1*x + T0, t = 32w*N/den); w5 As, w6 Bs (s = As*sy*r + Bs); w7 Kl (depth*8 = Kl*r); w8 ambient; w9 Dclamp = Kd/16; w10 Qinv (inv_w = dc*Qinv); w11 Dm (W = r*Dm). CPU folds scales with ldexpf.
- Overlay: dc = min(|den|, Dclamp); r = 2^(30+e)/dc, e = floor(log2 dc_min). CPU path if dc_max/dc_min > 1024 or den changes sign. s,t 24.8 of s10.5 units; rebase = min & ~(32w*256-1), then >>8. Light/fog 16-bit lanes (1.0 = 16384), l8 = (c*255)>>14. Fog dist = depth*sqrt(1+q^2) via VRSQL, no Newton. >8 corners: two passes + shared rebase.
- Budget: IMEM 1996 -> ~3.1-3.3 KB; DMEM 1296 -> ~1.7 KB. Subroutines wall_rcp8 / st8 / light8 / fog8 / rebase / dump reusable by step 4.

## Compare mode
- Draw test 12 "RSP WALLS" (n64_wall_rsp = n64_fan_rsp = 1; fps tag "RW"). Paused, A runs a compare: one frame where each RSP wall also runs the CPU corner code + fan_pack; overlay DMAs its MR_VTX records to an uncached malloc'd buffer (cap 512 corners, ~26 KB, freed after; "no memory" if it fails). Diff per field (x/y, rgb, a, s, t, W, inv_w), whole-texture rebase shifts counted separately. Screen: max diff and count > 1 per field, walls, corners, fallbacks, worst corner.

## Files
- rsp_marathon.S: saved state, CmdSetView, CmdSetDump, CmdWall4/8/16 -> wall_common, subroutines; split fan_common so fan_tri can be entered directly.
- rsp_surface_n64.h/.c: new ids, rsp_set_view(), rsp_set_dump().
- Rasterizer_N64.cpp: Begin() sends SET_VIEW; wall_cpu_corners() split from texture_vertical_polygon; wall_header() (false -> CPU path), wall_send(); draw_glow split into glow_bind() + send; wall_cmp_record()/finish(); keep s/m/t/g timers.
- sdl_n64.c: test_names[13], %13, +12; n64_wall_rsp, A handler, draw_wall_cmp().

## Sub-steps (each checked with the compare screen)
3a plumbing + compare + x/y, den, rcp+Newton -> W, inv_w (s,t = 0, white). 3b s,t + rebase (picture should match NORMAL). 3c light. 3d fog, then glow re-send.

## Risks
VU 32-bit saturation / wrong exponent (test oblique corridors, 2x/4x texture-scale walls); fallback count; autosync / reservation (RDP corruption or hang); texture width differs 4 MB vs 8 MB; saved state size; View CRC differs from NORMAL by design.

## Alternatives
- B: fork RDPQ_Triangle to take s*inv_w, t*inv_w, inv_w (exact affine ints per wall, no divide) — copies ~500 lines of libdragon internals.
- C: only fan_pack on the RSP (CPU sends float bits, RSP converts + 1/inv_w): simple, exact-ish, ~1.5 ms, 7 words per corner.
