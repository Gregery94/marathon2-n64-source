# RSP plan: wall/floor corner maths and triangle sending

Architect's plan, 2026-12-21. User: small differences (about 1/32 texel, 1/255 light/fog) are fine if it still looks good.

Status: steps 3 and 4 are done and are the default; step 5 (glow) is covered by re-sending the command; see STATE.md.

## Where the CPU time goes (Rasterizer_N64.cpp)
- Corner maths: `texture_vertical_polygon` / `texture_horizontal_polygon`, `light_at`, `fog_keep`, `rebase`. Each corner costs ~3-4 float divides and a sqrt, and each surface adds 1/wmax plus 2 divides.
- Triangle sending: `fan_corner` / `draw_fan`. Each corner needs 1/inv_w, ~9 float->int conversions and a 7-word write. The glow pass (`draw_glow`) sends every corner a second time. Triangle setup already runs on the RSP (rdpq).
- Clipping (RenderRasterize.cpp `render_node_floor_or_ceiling`, `render_node_side`): 64-bit cross products. It stays on the CPU.

## Design
- Our own overlay, `n64-port/src/rsp_marathon.S`. It includes `rsp_queue.inc` and `rsp_rdpq.inc` and sends fan triangles with `RDPQ_Triangle_Send_Async/End` into rdpq's RDP buffers.
- SET_VIEW, once per view: Wx, Wy, hw, hh, dtp, fine cos/sin (two-word), depth intensity, fog.
- WALL/FLOOR, per surface: a 4-word header (kind, count, flags, origin/vector int16, 1/(Wy*vk), ambient, texture size), then int16 x,y for each corner. A quad is ~8 words (36 today). At most 16 corners.
- The RSP works out s, t, inv_w, w, light and fog for 8 corners at a time, takes rebase as the minimum across them, and sends the fan.
- Glow is the same command re-sent with a flag.
- The CPU keeps clipping, `special_polygon`/`find_tex`, modes/bind, control panels, sky and flat surfaces. Before each command it sets the `rdpq_tracking` sync flags, as `draw_fan` does.
- Memory: ~1.3 of 4 KB DMEM, ~1.8 of 4 KB IMEM before the maths, +2-3 KB RDRAM. The same on 4 MB and 8 MB.

## Steps
0. Console baseline (user): photos of the overlay lines `v o t d w`, `W/F/S/O`, `prt s m t g` and RDP k/c/p/t, Survival no-fog spot; also `d` with the NONE draw test.
1. Toolchain: a do-nothing overlay, registered after rdpq starts. The debug screen shows "RSP OK" and the time of 1000 alternating rdpq/ours commands (the code-swap cost).
2. Fan passthrough: the CPU still does corners, the overlay only sends. Debug toggle; the picture must be pixel-identical.
3. Wall maths on the RSP, plus a compare mode against `fan_corner` (biggest difference per field, count of corners off by >1).
4. Floors and ceilings (fine yaw).
5. Glow by re-sending.
6. Only if the step 1 swap cost is big: texture/palette loads through our overlay.

Fallback, done first: skip clipping when a surface is fully inside its window (all endpoints world x > 0, projected at least 2 px inside x0/x1/y0/y1). Exact; ~1-2 ms/frame.
CPU-only extra: reuse converted corners for the glow pass, ~+1-2 fps.

## Expected
8-12 ms less per frame: no-fog Survival 16.7 -> ~20-22 fps with the overlay (medium-low confidence until step 0). The RDP caps us at ~30.
Risks: the RSP code-swap cost per bind/mode change (step 1 measures it); the audio mixer shares the RSP; it depends on libdragon internals (pinned by the toolchain tarball).

## Console measurement (2026-12-21, Sonic Electronic Ball Breakers, no aliens, no fog, overlay on: 14.4 fps, 69 ms)
- R 47 (vis 10.7, tree walk 27.2 of which drawing 16.8, objects 3.6, ~6 not broken down), P 14.7 (debug overlay 9.4), L 3.1, A 2.2. The CPU is the limit; nothing waits for the RDP.
- rdp k is just the clock (k + copy k = the frame); p (19.7 even with NONE) counts load/mode stalls, so it's an upper bound.
- The most the RSP can take: s 3.5 + t 3.7 + g 0.5 = 7.7 ms, net ~5-6 -> ~18-19 fps without the overlay (was 20-22). The glow-reuse idea is dead (0.5 ms).
- Clipping skip: 7-12 of ~130 surfaces; 14.2 vs 14.3 fps at the same spot: no gain.
- Hot spots: overlay text 7%, vis next_polygon_along_line/decide_where_vertex_leads ~6.5%, memset in rspq_next_buffer 2%, waits for the RSP ~3%, n64_ticks_us timers ~2% (always on), fan_corner ~2%.
- Architect's ranking: gate the timers behind overlay level 2 (~1-1.5 ms); split timer for the ~10 ms of tree walk outside drawing; visibility maths (2-4 ms, exact); RSP plan with the revised target, after the RSP TEST swap cost.
- Step 1 on console (2026-12-21): RSP OK. Ours 0.85 us/command, rdpq 2.3, alternating 19.3: swap cost 16.1 us per pair (~8 us per switch). That's RSP time, not CPU time: ~2 switches per surface x ~80 surfaces = ~1.3 ms of RSP a frame. Acceptable; step 6 (loads through our overlay) would cut it.
- With fine timers gated (overlay fps-only): 16.8 -> 20.0 fps (same spot not certain). rr line (full overlay): clipping c3.8, floor setup f2.3, wall setup w2.2, node loop n1.8, objects o0.3, rest of R z~4. Clipping is worth a look (64-bit cross products -> 32-bit where exact).
- Step 2 on console (2026-12-21, laggiest Survival speed-test spot, full overlay): pixel-identical (paused View CRC, Ares 4 MB + 8 MB). NORMAL vs RSP FANS: 10.4 vs 10.4 fps; prt t 5.3 -> 4.9, m 6.6 -> 5.7; R 71.0 -> 71.2; rdp c 10.1 -> 12.6, t 3.0 -> 4.5 (more RSP work from overlay swaps). No gain alone, as predicted; the gain must come from step 3.
