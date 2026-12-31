# Marathon's own RSP overlay (see docs/RSP_PLAN.md). Step 1: a command that
# does nothing, to measure what swapping our code in and out of the RSP costs.
# Step 2 (fan passthrough): the CPU still works out every corner of a
# triangle fan; the fan commands below only take the packed corners and send
# the triangles with libdragon's RSP triangle code (the same routine rdpq's own
# triangle command uses), so the picture is the same as sending them one by one.
# Step 3a (docs/RSP_STEP3_PLAN.md): the wall commands work out the corners' x/y,
# W and 1/W themselves from a few whole numbers the CPU sends per wall, then send
# the fan the same way (colour white for now).
# Step 3b: the same commands also work out s and t, with the rebase.
# Step 3c: and the light (r = g = b).
# Step 3d: and the fog (the alpha), and den may be scaled by a power of two (small walls).
# Step 4: floors and ceilings, by the same code with other numbers.
#include <rsp_queue.inc>

    .data
    RSPQ_BeginOverlayHeader
        RSPQ_DefineCommand CmdNop, 4
        RSPQ_DefineCommand CmdFan4, 4 + 4 * 20       # up to 4 corners
        RSPQ_DefineCommand CmdFan8, 4 + 8 * 20       # up to 8 corners
        RSPQ_DefineCommand CmdFan12, 4 + 12 * 20     # up to 12 corners
        RSPQ_DefineCommand CmdSetView, 24
        RSPQ_DefineCommand CmdSetDump, 8
        RSPQ_DefineCommand CmdWall4, 4 + 4 * (16 + 4)    # header of 16 words, then up to 4 corners
        RSPQ_DefineCommand CmdWall8, 4 + 4 * (16 + 8)
        RSPQ_DefineCommand CmdWall16, 4 + 4 * (16 + 16)
    RSPQ_EndOverlayHeader

    # What is kept between commands (the queue saves and restores it when the audio
    # mixer swaps this overlay out). The view, from SET_VIEW (steps 3b-3d use it; 3a only
    # keeps it): word 0 flags (bit 0 fog on), hw:i16 | hh+dtanpitch:i16, the light's
    # maximum_depth_intensity, the fog's start in the fog's own unit (8192 = the whole way from
    # start to end), 2^22/Wx and 2^22/Wy (0 when too small for it): the walls' and the floors'.
    # Then the compare's dump pointer (RDRAM, 0 = off), moved on by every dumped wall.
    RSPQ_BeginSavedState
VIEW_FLAGS:     .long 0
VIEW_HW_YSY:    .long 0
VIEW_MAXD:      .long 0
VIEW_FOG_ZS:    .long 0
VIEW_FOG_CQ:    .long 0
VIEW_FOG_CQF:   .long 0
DUMP_PTR:       .long 0
                .long 0
    RSPQ_EndSavedState

    # The light's multipliers: (2 * 255 * 2) and (255 * 2) for 1/16384 units, the cap 255
    .align 4
MR_LCONST:  .half 1020, 510, 255, 0, 0, 0, 0, 0

    # The fog's: sqrt(1 + u) / 2 as a cubic in u (u = (sx / Wx)^2, 0..1; all as 1.15), and 1020
    # (alpha units: z * 1020 / 32768, z = 8192 being 255). The view's numbers go in lanes 5-7.
    .align 4
MR_FCONST:  .half 16385, 8143, -1757, 401, 1020, 0, 0, 0

    # Scratch only, never kept between commands (the audio mixer can swap this
    # overlay out between two of them)
    .bss
    .align 4
MR_VTX:     .dcb.b 16 * 32          # the corners, laid out as rdpq stores them
    .align 3
MR_OUT:     .dcb.b 0xB0 * 2         # a triangle is built here and DMA'd out; two, so the next
                                    # can be built while the last one is still on its way
    .align 3
MR_ST:      .dcb.b 16 * 8           # a wall's s and t of every corner (24.8, before the rebase)

    .text
    .func CmdNop
CmdNop:
    j RSPQ_Loop
    nop
    .endfunc

    # The command: word 0 = (id) | corners << 16 | the triangle's command word (low 16 bits),
    # then per corner 5 words: x/y, rgba, s/t, w, 1/w. s5 gets the corners' address
    # (gp is already past the command, so start = gp + buffer - size + header).
    .func CmdFan4
CmdFan4:
    j fan_common
    li s5, %lo(RSPQ_DMEM_BUFFER) + 4 - (4 + 4 * 20)
    .endfunc

    .func CmdFan8
CmdFan8:
    j fan_common
    li s5, %lo(RSPQ_DMEM_BUFFER) + 4 - (4 + 8 * 20)
    .endfunc

    .func CmdFan12
CmdFan12:
    j fan_common
    li s5, %lo(RSPQ_DMEM_BUFFER) + 4 - (4 + 12 * 20)
    .endfunc

    .func fan_common
fan_common:
    addu s5, rspq_dmem_buf_ptr
    andi s1, a0, 0xFFFF             # the triangle's command word, for every triangle
    srl t0, a0, 16
    andi t0, 0xF                    # corners
    sll t1, t0, 5
    addiu t0, -2                    # triangles
    blez t0, fan_done
    move s7, t0                     # (counted in s7 for now)
    addiu t1, %lo(MR_VTX)           # end of the corner records
    li s6, %lo(MR_VTX)
    li t5, 0xFF                     # the flags rdpq's TriangleData puts in byte 7 (z is 0)
fan_copy:
    lw t0, 0(s5)
    lw t2, 4(s5)
    lw t3, 8(s5)
    lw t4, 12(s5)
    lw t6, 16(s5)
    sw t0, 0(s6)
    sw t5, 4(s6)
    sw t2, 8(s6)
    sw t3, 12(s6)
    sw t4, 16(s6)
    sw t6, 20(s6)
    addiu s5, 20
    addiu s6, 32
    bne s6, t1, fan_copy
    nop

    # The corners are in MR_VTX, s1 = the triangle word, s7 = the triangles (also
    # where the wall commands come in, once they have made their corners).
    # Triangle (0, k-1 | 1, k & ~1) for the newest corner k = 2, 3, 4, ...: the
    # slots the CPU path fills (corner k replaces slot 1 or 2 by its parity), so
    # the RSP sorts the corners in the same order and ties come out the same.
fan_send:
    move s5, s7                     # triangles left
    li s2, 0                        # which half of MR_OUT
    li s7, 2 * 32                   # newest corner's record, from MR_VTX
fan_tri:
    move a0, s1
    li v0, 2                        # no culling
    li a1, %lo(MR_VTX)
    addiu a2, s7, -32
    ori a2, 32
    addiu a2, %lo(MR_VTX)
    andi a3, s7, 0xFFDF
    addiu a3, %lo(MR_VTX)
    jal RDPQ_Triangle_Send_Async
    addiu s3, s2, %lo(MR_OUT)
    xori s2, 0xB0                   # the other half for the next one
RDPQ_Triangle_Cull:
RDPQ_Triangle_Clip:
    addiu s7, 32
    addiu s5, -1
    bgtz s5, fan_tri
    nop
fan_done:
    jal_and_j RDPQ_Triangle_Send_End, RSPQ_Loop
    .endfunc

    # The view: all of the command's words are kept as they come (see the saved state).
    # The last two are read from the buffer (gp is past the command: its start is
    # gp + buffer - 24, the 5th and 6th words 16 and 20 bytes on).
    .func CmdSetView
CmdSetView:
    sw a0, %lo(VIEW_FLAGS)
    sw a1, %lo(VIEW_HW_YSY)
    sw a2, %lo(VIEW_MAXD)
    sw a3, %lo(VIEW_FOG_ZS)
    lw t0, %lo(RSPQ_DMEM_BUFFER) - 8(rspq_dmem_buf_ptr)
    lw t1, %lo(RSPQ_DMEM_BUFFER) - 4(rspq_dmem_buf_ptr)
    sw t0, %lo(VIEW_FOG_CQ)
    sw t1, %lo(VIEW_FOG_CQF)
    j RSPQ_Loop
    nop
    .endfunc

    # The compare's buffer (RDRAM address, 0 = no dumping)
    .func CmdSetDump
CmdSetDump:
    sw a1, %lo(DUMP_PTR)
    j RSPQ_Loop
    nop
    .endfunc

    # A wall: word 0 = (id) | corners << 16 | dump << 22 | the triangle's command word
    # (low 16 bits), then 16 header words, then per corner x:i16 | y:i16 (screen pixels).
    # Bit 21 of word 0: a floor or ceiling (which screen axis each number runs along, below).
    # The CPU works out, for the screen x of every corner of a wall, the whole number
    #     den = vi * x + D0              (the same thing Marathon divides by, exact)
    # and depth = Wx * |C| / den, so 1/depth is proportional to den. For a floor den is |sy|, the
    # rows from the horizon (sy = hh + dtanpitch - y), so den runs along y, and
    # depth = Wy * |oz| / den. After the CPU's own rebase (nearest corner = 1.0) that gives, with
    # dmax the biggest den of the surface:
    #     1/W = den / dmax        W = dmax / den        (both s16.16, as fan_pack makes them)
    # Header words (each two 16-bit lanes; four vectors of 8 lanes, the last read by every pass):
    #   1  vi : i16           | P : u15       den is scaled by P so the biggest comes out in
    #   2  D0 : i32 (hi, lo)                  [2^29, 2^30)
    #   3  DM : u32 (hi, lo)  = dmax * P
    #   4  M  : u32 (hi, lo)  = 2^60 / DM     (in [2^30, 2^31))
    # The CPU only sends surfaces whose x (floors: x and y) are >= 0, whose den are all > 0 and
    # within a factor of 1024 of each other, and not closer than the CPU's own minimum depth of
    # 16, so nothing here needs a sign or a clamp.
    # s and t (3b) are each, in 24.8 of the s10.5 units fan_pack stores, a straight line across the
    # screen over den, and a constant:
    #     (A * u + C) * K / den + B
    # u is x for t, y for a wall's s (which is sy * Ks / den + Bs) and x for a floor's s (the plane's
    # world x and y are (a * x + c) * oz / sy + origin).
    # K / den comes from the same reciprocal as W (r1 ~ 2^48 / n): V = r1 * F >> 16, and then
    # (A * u + C) * V >> 32, with A and C scaled by the CPU to fill 32 bits. Then the rebase: the
    # smallest s (t) of the surface, cut down to a whole number of textures (the mask made from
    # word 16), comes off every corner, and the result goes into the record as s10.5. More than 8
    # corners: the smallest comes from both passes.
    #   5  As : i32 (hi, lo; lo signed, hi made to match)
    #   6  Cs : i32 (hi, lo; only the sum A * u + C has to fit 32 bits)
    #   7  Fs : i32
    #   8  Bs : i32 (24.8)
    #   9-12  At, Ct, Ft, Bt: the same for t
    # The light (3c), as the CPU's light_at, in units of 1/16384 (1.0 = 16384, a quarter of
    # Marathon's FIXED_ONE), 16-bit lanes. A corner's depth is Dn/8 * W (W is the 1/W's
    # reciprocal above, s16.16), so with y = Dn * W / 4 (the depth's 8 * depth / 4):
    #     shade = clamp(maxd4 - y, 0, 16384),   light = max(a, shade) + min(a, shade) / 2
    # and r = g = b = min(light * 255 / 16384, 255) (cut, not rounded, as the CPU's (int) is).
    #  13  Mx : u32 (hi, lo) = Dn * 2^14, y = W * Mx >> 32 (Dn = 8 * depth of the nearest corner)
    #  14  maxd4 : i16 | a4 : i16   maxd4 = maximum_depth_intensity / 4, a4 = ambient / 4 (0..16384)
    # Surfaces with a fixed light (shadeless, negative ambient, or everything too far to be lit)
    # are sent with Mx = 0, a4 = 0 and maxd4 = the light, which comes out as itself.
    # The fog (3d) is the CPU's alpha = 255 * (1 - clamp((d - start) / (end - start))), with d =
    # depth * sqrt(1 + (sx / Wx)^2) and sx = x - hw (floors: Wy for Wx). In the fog's unit (8192 to the
    # whole way from start to end, so S = 8192 / (end - start) of them to a world unit), 16-bit lanes:
    #     depth * S = W * Mf >> 32 (the same product as the light's; saturates at 32767)
    #     g / 2 = sqrt(1 + u) / 2, u = q^2, q = sx / Wx (q * 2^14 = sx * 128 * (2^22 / Wx) >> 15)
    #     z = 2 * (depth * S) * (g / 2) - start * S,  alpha = clamp(255 - z * 1020 / 32768, 0, 255)
    # The CPU sends nothing with |sx| >= 256, with |sx| > Wx (Wy), or when that is under 129.
    #  15  Mf : u32 (hi, lo) = (depth of the nearest corner) * S * 2^16, at most 2^31 - 1
    #  16  2^k : i16 | -(the texture's width) : i16      den (and so n, W, 1/W's maths) is scaled by
    #      2^k, so that walls whose den is small (dmax under 2^14) still fit P in 15 bits: x * 2^k goes
    #      into den = vi * x + D0, D0, At, Ct and Ks are scaled by 2^k by the CPU, and s and t come out
    #      the same. A floor's den is at most a few hundred, so its scale is in vi itself (+-2^m).
    .func CmdWall4
CmdWall4:
    j wall_common
    li s5, %lo(RSPQ_DMEM_BUFFER) + 4 - (4 + 4 * (16 + 4))
    .endfunc

    .func CmdWall8
CmdWall8:
    j wall_common
    li s5, %lo(RSPQ_DMEM_BUFFER) + 4 - (4 + 4 * (16 + 8))
    .endfunc

    .func CmdWall16
CmdWall16:
    j wall_common
    li s5, %lo(RSPQ_DMEM_BUFFER) + 4 - (4 + 4 * (16 + 16))
    .endfunc

    # Vector registers of the wall maths: C the header (8 lanes), X the corners' x, One and
    # Ke (256) and Two constants, D den, N den scaled by P, X' = N >> 9 (the reciprocal's input),
    # R the table's first guess r0 ~ 2^40 / N, E = N * r0 >> 16 (~ 2^24), ND = 2^24 - E (the
    # guess's error, negated), R1 ~ 2^48 / N after one Newton step, W and I (1/W) the results,
    # Q = N * M >> 32. (l = low word, h = high word of each 32-bit lane.)
    # 3b: C2 and C3 the header's s and t lanes (see above), Y the corners' y (a floor: x), Tn the
    # numerator and V the K / den of t, then of s, T and S the results.
    #define wv_C    $v01
    #define wv_X    $v02
    #define wv_One  $v03
    #define wv_Ke   $v04
    #define wv_Two  $v05
    #define wv_Dl   $v06
    #define wv_Dh   $v07
    #define wv_Nl   $v08
    #define wv_Nh   $v09
    #define wv_Xl   $v10
    #define wv_Xh   $v11
    #define wv_Rl   $v12
    #define wv_Rh   $v13
    #define wv_El   $v14
    #define wv_Eh   $v15
    #define wv_NDl  $v16
    #define wv_NDh  $v17
    #define wv_R1l  $v18
    #define wv_R1h  $v19
    #define wv_Wl   $v20
    #define wv_Wh   $v21
    #define wv_Ql   $v22
    #define wv_Qh   $v23
    #define wv_Il   $v24
    #define wv_Ih   $v25
    #define wv_C2   $v26
    #define wv_C3   $v27
    #define wv_Y    $v28
    #define wv_Tnl  $v06
    #define wv_Tnh  $v07
    #define wv_Vl   $v08
    #define wv_Vh   $v09
    #define wv_Tl   $v10
    #define wv_Th   $v11
    #define wv_Sl   $v14
    #define wv_Sh   $v15
    # 3c: C4 the header's last 8 lanes (loaded by every pass), Kc constants, Yl/Yh y, Md maxd4, Ll/Lh maxd4 - y, Pk the mask of 'below zero', A a4,
    # Hi/Lo the bigger/smaller of a and the shade, L the red/green/blue, B and Ap the record's words
    #define wv_C4   $v13
    #define wv_Kc   $v08
    #define wv_Yl   $v16
    #define wv_Yh   $v17
    #define wv_Md   $v18
    #define wv_Ll   $v19
    #define wv_Lh   $v22
    #define wv_Pk   $v23
    #define wv_A    $v28
    #define wv_Hi   $v29
    #define wv_Lo   $v06
    #define wv_L    $v07
    #define wv_B    $v09
    #define wv_Ap   $v12
    # 3d: Fc the fog's constants (and the view's), F depth * S, Sx sx and q, U u, P g / 2, Zt z,
    # Al the alpha
    #define wv_Fc   $v06
    #define wv_F    $v13
    #define wv_Sx   $v16
    #define wv_U    $v17
    #define wv_P    $v18
    #define wv_Zt   $v19
    #define wv_Al   $v22

    .func wall_common
wall_common:
    addu s5, rspq_dmem_buf_ptr      # the header
    addiu s0, s5, 48                # its last four words (light, fog, 2^k), read by every pass
    andi s1, a0, 0xFFFF             # the triangle's command word, for every triangle
    srl s2, a0, 16
    andi s2, 0x1F                   # corners
    addiu s7, s2, -2                # triangles (also what fan_send wants)
    blez s7, fan_done
    nop
    ldv wv_C.e0,  0,s5              # (ldv takes any address; the command is only 4-byte aligned)
    ldv wv_C.e4,  8,s5
    ldv wv_C2.e0, 16,s5
    ldv wv_C2.e4, 24,s5
    ldv wv_C3.e0, 32,s5
    ldv wv_C3.e4, 40,s5
    lh t8, 62(s5)                   # minus the texture's width: << 13 it is the rebase's mask
    addiu s5, 64                    # the corners
    sll t8, 13                      # (kept in t8 through the passes)
    vor wv_One, vzero, K1
    vor wv_Ke, vzero, K256
    vor wv_Two, vzero, K2

    # The records' first four words, for every corner: x/y as s15.2 (the CPU sends whole
    # pixels; x * 4 is what fan_pack makes), rdpq's flags, white, s = t = 0.
    move t1, s5
    li t2, %lo(MR_VTX)
    move t3, s2
    li t4, 0xFF
    li t5, -1
    lui t7, 0xFFFC
wall_init:
    lw t0, 0(t1)
    nop
    sll t6, t0, 2                   # (y's top two bits spill into x's low ones: masked off)
    and t0, t6, t7
    andi t6, 0xFFFC
    or t0, t6
    sw t0, 0(t2)
    sw t4, 4(t2)
    sw t5, 8(t2)
    sw zero, 12(t2)
    addiu t1, 4
    addiu t3, -1
    bgtz t3, wall_init
    addiu t2, 32

    li s6, %lo(MR_VTX)
    li s4, %lo(MR_ST)
    jal wall_pass8
    nop
    slti t0, s2, 9
    bnez t0, wall_rebase
    addiu s5, 32                    # (the next eight corners)
    jal wall_pass8
    nop

    # The rebase: the smallest s and t of the wall, cut down to whole textures (t8 = the mask), come
    # off every corner; what is left, as s10.5 (24.8 >> 8, never negative now), goes in the record
wall_rebase:
    lui t2, 0x7FFF
    ori t2, 0xFFFF                  # smallest s
    move t3, t2                     # smallest t
    li t0, %lo(MR_ST)
    move t1, s2
wall_min:
    lw t4, 0(t0)
    lw t5, 4(t0)
    slt t6, t4, t2
    beqz t6, wall_min_t
    nop
    move t2, t4
wall_min_t:
    slt t6, t5, t3
    beqz t6, wall_min_next
    nop
    move t3, t5
wall_min_next:
    addiu t1, -1
    bgtz t1, wall_min
    addiu t0, 8
    and t2, t8
    and t3, t8
    li t0, %lo(MR_ST)
    li t6, %lo(MR_VTX)
    move t1, s2
wall_pack:
    lw t4, 0(t0)
    lw t5, 4(t0)
    nop
    subu t4, t2
    subu t5, t3
    sra t4, 8
    sra t5, 8
    sll t4, 16
    andi t5, 0xFFFF
    or t4, t5
    sw t4, 12(t6)
    addiu t6, 32
    addiu t1, -1
    bgtz t1, wall_pack
    addiu t0, 8

    # The compare (the CPU asked for it with the flag, and gave a buffer): the records go out
    # to RDRAM, waited for, since the next command writes the same DMEM
wall_dump:
    srl t0, a0, 22
    andi t0, 1
    beqz t0, fan_send
    lw s0, %lo(DUMP_PTR)
    nop
    beqz s0, fan_send
    li s4, %lo(MR_VTX)
    sll t0, s2, 5
    addiu t0, -1                    # n * 32 bytes, one row
    jal DMAOut
    li t1, 0
    sll t0, s2, 5
    lw s0, %lo(DUMP_PTR)
    nop
    addu s0, t0
    j fan_send
    sw s0, %lo(DUMP_PTR)
    .endfunc

    # Eight corners at once, one per lane: s5 = their x/y words, s6 = their first record.
    # All the 32-bit maths is on pairs of 16-bit lanes (lo unsigned, hi signed), the same
    # way libdragon's own triangle code does it; vsar reads the 48-bit accumulator back.
    .func wall_pass8
wall_pass8:
    lsv wv_Rl.e0, 12,s0
    lsv wv_X.e0, 0,s5
    lsv wv_X.e1, 4,s5
    lsv wv_X.e2, 8,s5
    lsv wv_X.e3, 12,s5
    lsv wv_X.e4, 16,s5
    lsv wv_X.e5, 20,s5
    lsv wv_X.e6, 24,s5
    lsv wv_X.e7, 28,s5

    lsv wv_Y.e0, 2,s5
    lsv wv_Y.e1, 6,s5
    lsv wv_Y.e2, 10,s5
    lsv wv_Y.e3, 14,s5
    lsv wv_Y.e4, 18,s5
    lsv wv_Y.e5, 22,s5
    lsv wv_Y.e6, 26,s5
    lsv wv_Y.e7, 30,s5
    # which of x and y each straight line runs along: a wall's den and t along x, its s along y;
    # a floor's den along y, its s and t both along x
    srl t0, a0, 21
    andi t0, 1
    beqz t0, wall_axes
    vor wv_Xl, vzero, wv_X
    vor wv_Xl, vzero, wv_Y
    vor wv_Y, vzero, wv_X
wall_axes:

    # den = vi * x + D0 (x taken as unsigned: the CPU sends none below 0), scaled by 2^k:
    # x * 2^k in, and the CPU has scaled D0 (floors: k = 0, the scale is in vi)
    vmudn wv_Xl, wv_Xl, wv_Rl.e0
    vmudn wv_Dl, wv_Xl, wv_C.e0
    vmadm wv_Dl, wv_One, wv_C.e3
    vmadh wv_Dl, wv_One, wv_C.e2
    vsar wv_Dl, COP2_ACC_LO
    vsar wv_Dh, COP2_ACC_MD
    # n = den * P
    vmudn wv_Nl, wv_Dl, wv_C.e1
    vmadh wv_Nh, wv_Dh, wv_C.e1
    vsar wv_Nl, COP2_ACC_LO
    vsar wv_Nh, COP2_ACC_MD
    # the reciprocal's input: n >> 9, so that it is 2^10 .. 2^21 for every corner (the table
    # keeps about 10 bits, and its answer is a whole number, so both ends need that much)
    vmudl wv_Xl, wv_Nl, K128
    vmadm wv_Xh, wv_Nh, K128
    vsar wv_Xl, COP2_ACC_LO
    vsar wv_Xh, COP2_ACC_MD
    # r0 = 2^31 / (n >> 9) ~ 2^40 / n, one corner at a time (the reciprocal unit takes one lane)
    vrcph wv_Rh.e0, wv_Xh.e0
    vrcpl wv_Rl.e0, wv_Xl.e0
    vrcph wv_Rh.e0, vzero.e0
    vrcph wv_Rh.e1, wv_Xh.e1
    vrcpl wv_Rl.e1, wv_Xl.e1
    vrcph wv_Rh.e1, vzero.e0
    vrcph wv_Rh.e2, wv_Xh.e2
    vrcpl wv_Rl.e2, wv_Xl.e2
    vrcph wv_Rh.e2, vzero.e0
    vrcph wv_Rh.e3, wv_Xh.e3
    vrcpl wv_Rl.e3, wv_Xl.e3
    vrcph wv_Rh.e3, vzero.e0
    vrcph wv_Rh.e4, wv_Xh.e4
    vrcpl wv_Rl.e4, wv_Xl.e4
    vrcph wv_Rh.e4, vzero.e0
    vrcph wv_Rh.e5, wv_Xh.e5
    vrcpl wv_Rl.e5, wv_Xl.e5
    vrcph wv_Rh.e5, vzero.e0
    vrcph wv_Rh.e6, wv_Xh.e6
    vrcpl wv_Rl.e6, wv_Xl.e6
    vrcph wv_Rh.e6, vzero.e0
    vrcph wv_Rh.e7, wv_Xh.e7
    vrcpl wv_Rl.e7, wv_Xl.e7
    vrcph wv_Rh.e7, vzero.e0
    # E = n * r0 >> 16 (2^24 when the guess is exact); one Newton step: r1 = r0 * 2^8 + (r0 * (2^24 - E) >> 16).
    # The guess is never too big, so r1 is not either, and 2 is added to E so the whole-number
    # rounding in E can't make r1 too big (W * 1/W must not go past 1.0: rdpq assumes it).
    vmudl wv_El, wv_Nl, wv_Rl
    vmadm wv_El, wv_Nh, wv_Rl
    vmadn wv_El, wv_Nl, wv_Rh
    vmadh wv_El, wv_Nh, wv_Rh
    vsar wv_El, COP2_ACC_LO
    vsar wv_Eh, COP2_ACC_MD
    vaddc wv_El, wv_El, wv_Two
    vadd wv_Eh, wv_Eh, vzero
    vsubc wv_NDl, vzero, wv_El
    vsub wv_NDh, wv_Ke, wv_Eh
    vmudn wv_R1l, wv_Rl, K256
    vmadh wv_R1l, wv_Rh, K256
    vmadl wv_R1l, wv_Rl, wv_NDl
    vmadm wv_R1l, wv_Rh, wv_NDl
    vmadn wv_R1l, wv_Rl, wv_NDh
    vmadh wv_R1l, wv_Rh, wv_NDh
    vsar wv_R1l, COP2_ACC_LO
    vsar wv_R1h, COP2_ACC_MD
    # W = r1 * DM >> 32 (r1 ~ 2^48 / n, DM = n of the biggest corner)
    vmudl wv_Wl, wv_R1l, wv_C.e5
    vmadm wv_Wl, wv_R1h, wv_C.e5
    vmadn wv_Wl, wv_R1l, wv_C.e4
    vmadh wv_Wl, wv_R1h, wv_C.e4
    vsar wv_Wl, COP2_ACC_MD
    vsar wv_Wh, COP2_ACC_HI
    # 1/W = n * M >> 44
    vmudl wv_Ql, wv_Nl, wv_C.e7
    vmadm wv_Ql, wv_Nh, wv_C.e7
    vmadn wv_Ql, wv_Nl, wv_C.e6
    vmadh wv_Ql, wv_Nh, wv_C.e6
    vsar wv_Ql, COP2_ACC_MD
    vsar wv_Qh, COP2_ACC_HI
    vmudl wv_Il, wv_Ql, K16
    vmadn wv_Il, wv_Qh, K16
    vsar wv_Il, COP2_ACC_LO
    vsar wv_Ih, COP2_ACC_MD

    # 3b. t: the numerator Nn = Ta * x + Tc (exact), V = r1 * Ft >> 16 (~ K * 2^e / den),
    # t = Nn * V >> 32 (24.8, before the rebase)
    vmudn wv_Tnl, wv_X, wv_C3.e1
    vmadh wv_Tnl, wv_X, wv_C3.e0
    vmadm wv_Tnl, wv_One, wv_C3.e3
    vmadh wv_Tnl, wv_One, wv_C3.e2
    vsar wv_Tnl, COP2_ACC_LO
    vsar wv_Tnh, COP2_ACC_MD
    vmudl wv_Vl, wv_R1l, wv_C3.e5
    vmadm wv_Vl, wv_R1h, wv_C3.e5
    vmadn wv_Vl, wv_R1l, wv_C3.e4
    vmadh wv_Vl, wv_R1h, wv_C3.e4
    vsar wv_Vl, COP2_ACC_LO
    vsar wv_Vh, COP2_ACC_MD
    vmudl wv_Tl, wv_Tnl, wv_Vl
    vmadm wv_Tl, wv_Tnh, wv_Vl
    vmadn wv_Tl, wv_Tnl, wv_Vh
    vmadh wv_Tl, wv_Tnh, wv_Vh
    vsar wv_Tl, COP2_ACC_MD
    vsar wv_Th, COP2_ACC_HI
    vaddc wv_Tl, wv_Tl, wv_C3.e7
    vadd wv_Th, wv_Th, wv_C3.e6
    # s: the same with its own numbers, along y for a wall (along x for a floor: swapped above)
    vmudn wv_Tnl, wv_Y, wv_C2.e1
    vmadh wv_Tnl, wv_Y, wv_C2.e0
    vmadm wv_Tnl, wv_One, wv_C2.e3
    vmadh wv_Tnl, wv_One, wv_C2.e2
    vsar wv_Tnl, COP2_ACC_LO
    vsar wv_Tnh, COP2_ACC_MD
    vmudl wv_Vl, wv_R1l, wv_C2.e5
    vmadm wv_Vl, wv_R1h, wv_C2.e5
    vmadn wv_Vl, wv_R1l, wv_C2.e4
    vmadh wv_Vl, wv_R1h, wv_C2.e4
    vsar wv_Vl, COP2_ACC_LO
    vsar wv_Vh, COP2_ACC_MD
    vmudl wv_Sl, wv_Tnl, wv_Vl
    vmadm wv_Sl, wv_Tnh, wv_Vl
    vmadn wv_Sl, wv_Tnl, wv_Vh
    vmadh wv_Sl, wv_Tnh, wv_Vh
    vsar wv_Sl, COP2_ACC_MD
    vsar wv_Sh, COP2_ACC_HI
    vaddc wv_Sl, wv_Sl, wv_C2.e7
    vadd wv_Sh, wv_Sh, wv_C2.e6
    # 3c. light. y = W * Mx >> 32 (units of 1/16384), then maxd4 - y as 32 bits: the high word
    # is 0 or below, and below 0 means no light left (the mask, Pk, takes it all off)
    li t0, %lo(MR_LCONST)
    lqv wv_Kc,0, 0,t0
    ldv wv_C4.e0, 0,s0
    ldv wv_C4.e4, 8,s0
    vmudl wv_Yl, wv_Wl, wv_C4.e1
    vmadm wv_Yl, wv_Wh, wv_C4.e1
    vmadn wv_Yl, wv_Wl, wv_C4.e0
    vmadh wv_Yl, wv_Wh, wv_C4.e0
    vsar wv_Yl, COP2_ACC_MD
    vsar wv_Yh, COP2_ACC_HI
    vor wv_Md, vzero, wv_C4.e2
    vsubc wv_Ll, wv_Md, wv_Yl
    vsub wv_Lh, vzero, wv_Yh
    vmudh wv_Pk, wv_Lh, K32768
    vlt wv_Ll, wv_Ll, K16384
    vsub wv_Ll, wv_Ll, wv_Pk
    vge wv_Ll, wv_Ll, vzero
    vor wv_A, vzero, wv_C4.e3
    vge wv_Hi, wv_Ll, wv_A
    vlt wv_Lo, wv_Ll, wv_A
    # r = (big * 2 + small) * 255 / 32768, done as (big * 1020 + small * 510) >> 16, capped at 255
    vmudn wv_L, wv_Hi, wv_Kc.e0
    vmadn wv_L, wv_Lo, wv_Kc.e1
    vsar wv_L, COP2_ACC_MD
    vlt wv_L, wv_L, wv_Kc.e2
    # the record's colour word: r g in the first half (l * 257), b and alpha 255 in the second
    vmudn wv_B, wv_L, K256
    vsar wv_Ap, COP2_ACC_LO
    vmadn wv_B, wv_L, K1
    vsar wv_B, COP2_ACC_LO
    # 3d. the fog's alpha (255 when the view has none)
    lw t0, %lo(VIEW_FLAGS)
    nop
    andi t0, 1
    beqz t0, wall_nofog
    vor wv_Al, vzero, wv_Kc.e2
    li t0, %lo(MR_FCONST)
    lqv wv_Fc,0, 0,t0
    li t0, %lo(VIEW_FOG_ZS)
    lsv wv_Fc.e5, 2,t0
    srl t1, a0, 19                  # (a floor's sx is over Wy: the next word)
    andi t1, 4
    addu t1, t0
    lsv wv_Fc.e6, 6,t1
    li t0, %lo(VIEW_HW_YSY)
    lsv wv_Fc.e7, 0,t0
    # depth * S: W * Mf >> 32, the last vmadh's result is the high part cut to 16 bits (saturated)
    # (F and C4 are the same register: only the last one writes it)
    vmudl wv_Zt, wv_Wl, wv_C4.e5
    vmadm wv_Zt, wv_Wh, wv_C4.e5
    vmadn wv_Zt, wv_Wl, wv_C4.e4
    vmadh wv_F, wv_Wh, wv_C4.e4
    # u = (sx / Wx)^2 as 1.15 (q at 2^14, so q^2 comes out at 2^13: twice doubled)
    vsub wv_Sx, wv_X, wv_Fc.e7
    vmudh wv_Sx, wv_Sx, K128
    vmulf wv_Sx, wv_Sx, wv_Fc.e6
    vmulf wv_U, wv_Sx, wv_Sx
    vadd wv_U, wv_U, wv_U
    vadd wv_U, wv_U, wv_U
    # g / 2 = c0 + u * (c1 + u * (c2 + u * c3))
    vmulf wv_Zt, wv_U, wv_Fc.e3
    vadd wv_P, wv_Zt, wv_Fc.e2
    vmulf wv_Zt, wv_U, wv_P
    vadd wv_P, wv_Zt, wv_Fc.e1
    vmulf wv_Zt, wv_U, wv_P
    vadd wv_P, wv_Zt, wv_Fc.e0
    # z = depth * S * g - start * S; alpha = 255 - z * 1020 / 32768, kept in 0..255
    vmulf wv_Zt, wv_F, wv_P
    vadd wv_Zt, wv_Zt, wv_Zt
    vsub wv_Zt, wv_Zt, wv_Fc.e5
    vmulf wv_Zt, wv_Zt, wv_Fc.e4
    vsub wv_Zt, vzero, wv_Zt
    vadd wv_Al, wv_Zt, wv_Kc.e2
    vge wv_Al, wv_Al, vzero
    vlt wv_Al, wv_Al, wv_Kc.e2
wall_nofog:
    vor wv_Ap, wv_Ap, wv_Al
    # into the records: the colour, W and 1/W as whole + fraction words
    ssv wv_B.e0, 8,s6
    ssv wv_Ap.e0, 10,s6
    ssv wv_Wh.e0, 16,s6
    ssv wv_Wl.e0, 18,s6
    ssv wv_Ih.e0, 20,s6
    ssv wv_Il.e0, 22,s6
    ssv wv_Sh.e0, 0,s4
    ssv wv_Sl.e0, 2,s4
    ssv wv_Th.e0, 4,s4
    ssv wv_Tl.e0, 6,s4
    addiu s4, 8
    addiu s6, 32
    ssv wv_B.e1, 8,s6
    ssv wv_Ap.e1, 10,s6
    ssv wv_Wh.e1, 16,s6
    ssv wv_Wl.e1, 18,s6
    ssv wv_Ih.e1, 20,s6
    ssv wv_Il.e1, 22,s6
    ssv wv_Sh.e1, 0,s4
    ssv wv_Sl.e1, 2,s4
    ssv wv_Th.e1, 4,s4
    ssv wv_Tl.e1, 6,s4
    addiu s4, 8
    addiu s6, 32
    ssv wv_B.e2, 8,s6
    ssv wv_Ap.e2, 10,s6
    ssv wv_Wh.e2, 16,s6
    ssv wv_Wl.e2, 18,s6
    ssv wv_Ih.e2, 20,s6
    ssv wv_Il.e2, 22,s6
    ssv wv_Sh.e2, 0,s4
    ssv wv_Sl.e2, 2,s4
    ssv wv_Th.e2, 4,s4
    ssv wv_Tl.e2, 6,s4
    addiu s4, 8
    addiu s6, 32
    ssv wv_B.e3, 8,s6
    ssv wv_Ap.e3, 10,s6
    ssv wv_Wh.e3, 16,s6
    ssv wv_Wl.e3, 18,s6
    ssv wv_Ih.e3, 20,s6
    ssv wv_Il.e3, 22,s6
    ssv wv_Sh.e3, 0,s4
    ssv wv_Sl.e3, 2,s4
    ssv wv_Th.e3, 4,s4
    ssv wv_Tl.e3, 6,s4
    addiu s4, 8
    addiu s6, 32
    ssv wv_B.e4, 8,s6
    ssv wv_Ap.e4, 10,s6
    ssv wv_Wh.e4, 16,s6
    ssv wv_Wl.e4, 18,s6
    ssv wv_Ih.e4, 20,s6
    ssv wv_Il.e4, 22,s6
    ssv wv_Sh.e4, 0,s4
    ssv wv_Sl.e4, 2,s4
    ssv wv_Th.e4, 4,s4
    ssv wv_Tl.e4, 6,s4
    addiu s4, 8
    addiu s6, 32
    ssv wv_B.e5, 8,s6
    ssv wv_Ap.e5, 10,s6
    ssv wv_Wh.e5, 16,s6
    ssv wv_Wl.e5, 18,s6
    ssv wv_Ih.e5, 20,s6
    ssv wv_Il.e5, 22,s6
    ssv wv_Sh.e5, 0,s4
    ssv wv_Sl.e5, 2,s4
    ssv wv_Th.e5, 4,s4
    ssv wv_Tl.e5, 6,s4
    addiu s4, 8
    addiu s6, 32
    ssv wv_B.e6, 8,s6
    ssv wv_Ap.e6, 10,s6
    ssv wv_Wh.e6, 16,s6
    ssv wv_Wl.e6, 18,s6
    ssv wv_Ih.e6, 20,s6
    ssv wv_Il.e6, 22,s6
    ssv wv_Sh.e6, 0,s4
    ssv wv_Sl.e6, 2,s4
    ssv wv_Th.e6, 4,s4
    ssv wv_Tl.e6, 6,s4
    addiu s4, 8
    addiu s6, 32
    ssv wv_B.e7, 8,s6
    ssv wv_Ap.e7, 10,s6
    ssv wv_Wh.e7, 16,s6
    ssv wv_Wl.e7, 18,s6
    ssv wv_Ih.e7, 20,s6
    ssv wv_Il.e7, 22,s6
    ssv wv_Sh.e7, 0,s4
    ssv wv_Sl.e7, 2,s4
    ssv wv_Th.e7, 4,s4
    ssv wv_Tl.e7, 6,s4
    addiu s4, 8
    jr ra
    addiu s6, 32
    .endfunc

#include <rsp_rdpq.inc>
