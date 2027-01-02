/*
 * positron_accel/cegcc/accel_armv7_neon_d16.S
 *
 * Hand-written ARMv7-A NEON (Advanced SIMD) kernels strictly constrained to
 * d0-d15 (q0-q7) ONLY so WinCE 5.2 / WM 6.x lazy FPU context switching
 * (which only guarantees saving d0-d15) can never corrupt register state.
 *
 * ZERO d16-d31 / q8-q15 usage (enforced by objdump + dumpbin hard gates).
 * Alignment-safe under CP15 A=1 strict alignment.
 */

    .syntax unified
    .arm
    .fpu neon
    .text

/* Four lane structure loads/stores touch exactly 16 bytes, at any alignment.
 * Full-register vld4.8 would touch 32 bytes (eight pixels). */
    .macro pacc_load4 a, b, c, d, ptr
    vld4.8      {\a[0], \b[0], \c[0], \d[0]}, [\ptr]!
    vld4.8      {\a[1], \b[1], \c[1], \d[1]}, [\ptr]!
    vld4.8      {\a[2], \b[2], \c[2], \d[2]}, [\ptr]!
    vld4.8      {\a[3], \b[3], \c[3], \d[3]}, [\ptr]!
    .endm

    .macro pacc_store4 a, b, c, d, ptr
    vst4.8      {\a[0], \b[0], \c[0], \d[0]}, [\ptr]!
    vst4.8      {\a[1], \b[1], \c[1], \d[1]}, [\ptr]!
    vst4.8      {\a[2], \b[2], \c[2], \d[2]}, [\ptr]!
    vst4.8      {\a[3], \b[3], \c[3], \d[3]}, [\ptr]!
    .endm

    .macro pacc_premul_channel channel
    vmull.u8    q2, \channel, d3
    vmov.i16    q3, #128
    vadd.i16    q2, q2, q3
    vshr.u16    q3, q2, #8
    vadd.i16    q2, q2, q3
    vshrn.u16   \channel, q2, #8
    .endm

/* r0=dst BGRA, r1=src RGBA, r2=four-pixel groups. Only d0-d7. */
    .align 2
    .global pacc_v7_neon_premultiply_rgba_to_bgra_4
pacc_v7_neon_premultiply_rgba_to_bgra_4:
    cmp         r2, #0
    bxle        lr
.Lpremul4:
    pacc_load4  d0, d1, d2, d3, r1
    pacc_premul_channel d0
    pacc_premul_channel d1
    pacc_premul_channel d2
    /* Structure stores require an ascending register list. Swap R/B first. */
    vswp        d0, d2
    pacc_store4 d0, d1, d2, d3, r0
    subs        r2, r2, #1
    bne         .Lpremul4
    bx          lr

    .macro pacc_blend_channel dst, src
    vmull.u8    q4, \dst, d10
    vadd.i16    q4, q4, q6
    vshr.u16    q7, q4, #8
    vadd.i16    q4, q4, q7
    vshrn.u16   d8, q4, #8
    vqadd.u8    d8, d8, \src
    /* C leaves the entire destination unchanged when source alpha is zero. */
    vbif        \dst, d8, d11
    .endm

/* r0=dst BGRA, r1=src BGRA, r2=four-pixel groups. Only d0-d15.
 * Match the opaque-target C contract: nonzero source alpha sets dst A=255. */
    .align 2
    .global pacc_v7_neon_blend_premul_bgra_over_4
pacc_v7_neon_blend_premul_bgra_over_4:
    cmp         r2, #0
    bxle        lr
    vpush       {d8-d15}
    vmov.i16    q6, #128
.Lblend4:
    pacc_load4  d0, d1, d2, d3, r1
    mov         r3, r0
    pacc_load4  d4, d5, d6, d7, r3
    vmvn        d10, d3
    vceq.i8     d11, d3, #0
    pacc_blend_channel d4, d0
    pacc_blend_channel d5, d1
    pacc_blend_channel d6, d2
    vmov.i8     d8, #255
    vbif        d7, d8, d11
    pacc_store4 d4, d5, d6, d7, r0
    subs        r2, r2, #1
    bne         .Lblend4
    vpop        {d8-d15}
    bx          lr

/* -------------------------------------------------------------------------
 * int pacc_v7_neon_probe_asm(void)
 *
 * Executes NEON instructions strictly in q0-q1 (d0-d3, caller-saved).
 * Traps cleanly via Win32 SEH (EXCEPTION_ILLEGAL_INSTRUCTION) on CPUs or
 * ROMs without NEON enabled; returns 1 on verified execution.
 * ------------------------------------------------------------------------- */
    .align 2
    .global pacc_v7_neon_probe_asm
pacc_v7_neon_probe_asm:
    vmov.i16    q0, #123
    vmov.i16    q1, #45
    vadd.i16    q0, q0, q1
    vmov.u16    r0, d0[0]
    vmov.u16    r1, d1[3]
    add         r0, r0, r1
    cmp         r0, #336
    moveq       r0, #1
    movne       r0, #0
    bx          lr

/* -------------------------------------------------------------------------
 * void pacc_v7_neon_pcm_fltp_to_s16le_4(
 *     short *dst,            // r0 (2-byte aligned)
 *     const float *left,     // r1 (4-byte aligned)
 *     const float *right,    // r2 (4-byte aligned when channels == 2)
 *     int count4,            // r3 (> 0, number of 4-sample groups)
 *     int channels)          // [sp, #0] (1 or 2)
 *
 * Uses ONLY q0-q2 (d0-d5, caller-saved).
 * Scale = 32768.0f -> vcvt.s32.f32 (NaN->0) -> vqmovn.s32 (saturate s16)
 * Stereo interleave via vst2.16 {d0, d1}, [r0]! in one instruction.
 * ------------------------------------------------------------------------- */
    .align 2
    .global pacc_v7_neon_pcm_fltp_to_s16le_4
pacc_v7_neon_pcm_fltp_to_s16le_4:
    ldr         r12, [sp, #0]
    cmp         r3, #0
    bxle        lr
    movw        r12, #0x0000
    movt        r12, #0x4700            @ 32768.0f (IEEE-754)
    vdup.32     q2, r12
    ldr         r12, [sp, #0]
    cmp         r12, #2
    beq         .Lpcm_stereo

.Lpcm_mono:
    vld1.32     {q0}, [r1]!
    vmul.f32    q0, q0, q2
    vcvt.s32.f32 q0, q0
    vqmovn.s32  d0, q0
    vst1.16     {d0}, [r0]!
    subs        r3, r3, #1
    bne         .Lpcm_mono
    bx          lr

.Lpcm_stereo:
    vld1.32     {q0}, [r1]!
    vld1.32     {q1}, [r2]!
    vmul.f32    q0, q0, q2
    vmul.f32    q1, q1, q2
    vcvt.s32.f32 q0, q0
    vcvt.s32.f32 q1, q1
    vqmovn.s32  d0, q0
    vqmovn.s32  d1, q1
    vst2.16     {d0, d1}, [r0]!
    subs        r3, r3, #1
    bne         .Lpcm_stereo
    bx          lr

/* -------------------------------------------------------------------------
 * void pacc_v7_neon_yuv420_to_rgb565_quads(
 *     unsigned short *d0,       // r0 (row y RGB565 dst, 2-byte aligned)
 *     unsigned short *d1,       // r1 (row y+1 RGB565 dst, or NULL)
 *     const unsigned char *y0,  // r2 (row y luma, any alignment)
 *     const unsigned char *y1,  // r3 (row y+1 luma, or NULL)
 *     const unsigned char *up,  // [sp, #0]  (chroma U row, any alignment)
 *     const unsigned char *vp,  // [sp, #4]  (chroma V row, any alignment)
 *     int quads,                // [sp, #8]  (>= 1, each quad = 4x2 pixels)
 *     int full_range)           // [sp, #12] (0 = BT.601 limited, 1 = full)
 *
 * Bit-exact with pacc_c_yuv420_to_rgb565!
 * Uses ONLY q0-q7 (d0-d15); saves/restores callee-saved d8-d15.
 *   d0 = [c_y, c_vr, c_ug, c_vg] (s16)
 *   d1 = [c_ub, 0,    0,    0  ] (s16)
 *   q1 = r_off[0..3] (s32)
 *   q2 = g_off[0..3] (s32)
 *   q3 = b_off[0..3] (s32)
 *   q4, q5, q6 = per-row pixel workspace
 *   q7 = [128, 128, 128, 128] (s32)
 * ------------------------------------------------------------------------- */
    .align 2
    .global pacc_v7_neon_yuv420_to_rgb565_quads
pacc_v7_neon_yuv420_to_rgb565_quads:
    push        {r4-r10, lr}            @ 32 bytes
    vpush       {d8-d15}                @ 64 bytes -> total 96 bytes (8B aligned)

    ldr         r4, [sp, #96]           @ r4 = up
    ldr         r5, [sp, #100]          @ r5 = vp
    ldr         r6, [sp, #104]          @ r6 = quads
    ldr         r7, [sp, #108]          @ r7 = full_range
    cmp         r6, #0
    ble         .Lyuv_done

    cmp         r7, #0
    bne         .Lyuv_const_full

    /* BT.601 limited range: c_y=298, c_vr=409, c_ug=-100, c_vg=-208, c_ub=516, y_bias=16 */
    movw        r8,  #298
    movw        r9,  #409
    mvn         r10, #99                @ -100
    mvn         r12, #207               @ -208
    vmov.16     d0[0], r8
    vmov.16     d0[1], r9
    vmov.16     d0[2], r10
    vmov.16     d0[3], r12
    movw        r8,  #516
    vmov.16     d1[0], r8
    mov         r7,  #16                @ r7 = y_bias
    b           .Lyuv_const_ready

.Lyuv_const_full:
    /* BT.601 full range: c_y=256, c_vr=359, c_ug=-88, c_vg=-183, c_ub=454, y_bias=0 */
    movw        r8,  #256
    movw        r9,  #359
    mvn         r10, #87                @ -88
    mvn         r12, #182               @ -183
    vmov.16     d0[0], r8
    vmov.16     d0[1], r9
    vmov.16     d0[2], r10
    vmov.16     d0[3], r12
    movw        r8,  #454
    vmov.16     d1[0], r8
    mov         r7,  #0                 @ r7 = y_bias

.Lyuv_const_ready:
    mov         r8,  #128
    vdup.32     q7,  r8                 @ q7 = [128, 128, 128, 128] (s32)

.Lyuv_quad_loop:
    /* Load 2 U bytes and 2 V bytes (100% alignment-safe, 0 overread) */
    ldrb        r9,  [r4], #1
    ldrb        r10, [r4], #1
    sub         r9,  r9,  #128
    sub         r10, r10, #128
    vmov.16     d8[0], r9
    vmov.16     d8[1], r9
    vmov.16     d8[2], r10
    vmov.16     d8[3], r10

    ldrb        r9,  [r5], #1
    ldrb        r10, [r5], #1
    sub         r9,  r9,  #128
    sub         r10, r10, #128
    vmov.16     d9[0], r9
    vmov.16     d9[1], r9
    vmov.16     d9[2], r10
    vmov.16     d9[3], r10

    /* Compute 4-lane s32 chroma offsets shared by Row 0 and Row 1 */
    vmull.s16   q1, d9, d0[1]           @ q1 = r_off
    vmull.s16   q2, d8, d0[2]           @ q2 = c_ug * d
    vmlal.s16   q2, d9, d0[3]           @ q2 = g_off
    vmull.s16   q3, d8, d1[0]           @ q3 = b_off

    /* ---- Row 0: 4 pixels from y0 (r2) -> d0 (r0) ---- */
    tst         r2, #3
    ldreq       r9, [r2], #4
    beq         1f
    ldrb        r9,  [r2], #1
    ldrb        r10, [r2], #1
    orr         r9,  r9, r10, lsl #8
    ldrb        r10, [r2], #1
    orr         r9,  r9, r10, lsl #16
    ldrb        r10, [r2], #1
    orr         r9,  r9, r10, lsl #24
1:
    vmov.32     d8[0], r9
    vmovl.u8    q4, d8
    vdup.16     d9, r7
    vsub.i16    d8, d8, d9
    vmov        q5, q7
    vmlal.s16   q5, d8, d0[0]           @ q5 = yv[0..3] (s32)

    vadd.s32    q4, q5, q1              @ q4 = yv + r_off
    vadd.s32    q6, q5, q2              @ q6 = yv + g_off
    vadd.s32    q5, q5, q3              @ q5 = yv + b_off

    vqshrun.s32 d8,  q4, #8             @ d8  = R u16 (>= 0)
    vqshrun.s32 d9,  q6, #8             @ d9  = G u16 (>= 0) -> q4 = {R, G}
    vqshrun.s32 d10, q5, #8             @ d10 = B u16 (>= 0)

    vqmovn.u16  d12, q4                 @ d12 = [R0..R3, G0..G3] u8 (0..255)
    vqmovn.u16  d13, q5                 @ d13 = [B0..B3, ......] u8 (0..255)
    vmovl.u8    q4,  d12                @ d8 = R u16, d9 = G u16
    vmovl.u8    q5,  d13                @ d10 = B u16

    vshl.i16    d8,  d8,  #8
    vshl.i16    d9,  d9,  #8
    vshl.i16    d10, d10, #8
    vsri.u16    d8,  d9,  #5
    vsri.u16    d8,  d10, #11
    vst1.16     {d8}, [r0]!

    /* ---- Row 1 (if y1 != NULL): 4 pixels from y1 (r3) -> d1 (r1) ---- */
    cmp         r3, #0
    beq         .Lyuv_next_quad

    tst         r3, #3
    ldreq       r9, [r3], #4
    beq         2f
    ldrb        r9,  [r3], #1
    ldrb        r10, [r3], #1
    orr         r9,  r9, r10, lsl #8
    ldrb        r10, [r3], #1
    orr         r9,  r9, r10, lsl #16
    ldrb        r10, [r3], #1
    orr         r9,  r9, r10, lsl #24
2:
    vmov.32     d8[0], r9
    vmovl.u8    q4, d8
    vdup.16     d9, r7
    vsub.i16    d8, d8, d9
    vmov        q5, q7
    vmlal.s16   q5, d8, d0[0]

    vadd.s32    q4, q5, q1
    vadd.s32    q6, q5, q2
    vadd.s32    q5, q5, q3

    vqshrun.s32 d8,  q4, #8
    vqshrun.s32 d9,  q6, #8
    vqshrun.s32 d10, q5, #8

    vqmovn.u16  d12, q4
    vqmovn.u16  d13, q5
    vmovl.u8    q4,  d12
    vmovl.u8    q5,  d13

    vshl.i16    d8,  d8,  #8
    vshl.i16    d9,  d9,  #8
    vshl.i16    d10, d10, #8
    vsri.u16    d8,  d9,  #5
    vsri.u16    d8,  d10, #11
    vst1.16     {d8}, [r1]!

.Lyuv_next_quad:
    subs        r6, r6, #1
    bne         .Lyuv_quad_loop

.Lyuv_done:
    vpop        {d8-d15}
    pop         {r4-r10, pc}
