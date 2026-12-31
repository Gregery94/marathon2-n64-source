#!/usr/bin/env python3
"""Checks, after the link, that the visibility pass's code sits as RenderVisTree.cpp
(VIS_CODE) means it to: all in one run under 16 KB, so its functions can't push each
other out of the console's instruction cache.
  check_vis_layout.py <nm> <elf>"""
import subprocess, sys

ICACHE = 16 * 1024
PASS = ("build_render_tree", "build_render_tree_here", "cast_render_ray", "next_polygon_along_line", "decide_where_vertex_leads",
        "PUSH_POLYGON_INDEX", "calculate_line_clipping_information", "calculate_endpoint_clipping_information",
        "initialize_polygon_queue", "initialize_render_tree", "initialize_clip_data", "follow_openings", "transform_endpoint")
# (a small one may be inlined into its callers; these can't all be)
NEEDED = ("build_render_tree_here", "cast_render_ray", "next_polygon_along_line")

nm, elf = sys.argv[1:3]
out = subprocess.run([nm, "-S", elf], capture_output=True, text=True, check=True).stdout
found = []
for line in out.splitlines():
    f = line.split()
    if len(f) == 4 and f[2] in "tTwW" and "18RenderVisTreeClass" in f[3]:
        for p in PASS:
            if str(len(p)) + p in f[3]:
                found.append((int(f[0], 16) & 0xffffffff, int(f[1], 16), p))
missing = [p for p in NEEDED if p not in (x[2] for x in found)]
if missing:
    sys.exit("check_vis_layout: not found: " + ", ".join(missing))
lo = min(a for a, _, _ in found)
hi = max(a + n for a, n, _ in found)
if hi - lo > ICACHE:
    for a, n, p in sorted(found):
        print("  %08x %5d %s" % (a, n, p))
    sys.exit("check_vis_layout: the visibility pass's code spans %d bytes, over %d" % (hi - lo, ICACHE))
print("visibility code: %d bytes at %08x (fits the instruction cache)" % (hi - lo, lo))
