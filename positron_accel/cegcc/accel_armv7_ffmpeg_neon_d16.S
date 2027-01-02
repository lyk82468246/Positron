/*
 * positron_accel/cegcc/accel_armv7_ffmpeg_neon_d16.S
 *
 * FFmpeg 3.4.14 official ARMv7 NEON DSP kernels adapted strictly to d0-d15
 * (q0-q7) ONLY for Windows CE 5.2 / WM 6.x lazy FPU context-switch safety.
 *
 * Derived from FFmpeg 3.4.14 LGPLv2.1+ sources:
 *   - libavcodec/arm/h264idct_neon.S  (H.264 4x4 IDCT & DC Add)
 *   - libavcodec/arm/h264cmc_neon.S   (H.264 8x8 & 4x4 Chroma MC)
 *   - libavutil/arm/float_dsp_neon.S  (AAC-LC Float DSP)
 *
 * STRICT RULES:
 *   - ZERO d16-d31 / q8-q15 register usage (enforced by objdump + dumpbin).
 *   - Callee-saved d8-d15 saved/restored with vpush/vpop whenever touched.
 *   - Alignment-safe under CP15 A=1 (no :64/:128 strict qualifiers on
 *     unvalidated pointers, no unaligned ldrd).
 */

    .syntax unified
    .arm
    .fpu neon
    .text

/* =========================================================================
 * 1. H.264 8-bit 4x4 IDCT & DC Add (from libavcodec/arm/h264idct_neon.S)
 *    Remapped: q8->q4 (d8,d9), d18/d19->d10/d11 (q5), q15->q6 (d12,d13)
 * ========================================================================= */

/* void pacc_v7_h264_idct_add_neon_d16(uint8_t *dst, int16_t *block, int stride) */
    .align 2
    .global pacc_v7_h264_idct_add_neon_d16
pacc_v7_h264_idct_add_neon_d16:
    vpush           {d8-d13}
    vld1.16         {d0-d3},  [r1]
    vmov.i16        q6, #0

    vswp            d1,  d2
    vst1.16         {q6},     [r1]!
    vadd.i16        d4,  d0,  d1
    vst1.16         {q6},     [r1]!
    vshr.s16        q4,  q1,  #1
    vsub.i16        d5,  d0,  d1
    vadd.i16        d6,  d2,  d9
    vsub.i16        d7,  d8,  d3
    vadd.i16        q0,  q2,  q3
    vsub.i16        q1,  q2,  q3

    vtrn.16         d0,  d1
    vtrn.16         d3,  d2
    vtrn.32         d0,  d3
    vtrn.32         d1,  d2

    vadd.i16        d4,  d0,  d3
    vld1.32         {d10[0]}, [r0], r2
    vswp            d1,  d3
    vshr.s16        q4,  q1,  #1
    vld1.32         {d11[1]}, [r0], r2
    vsub.i16        d5,  d0,  d1
    vld1.32         {d10[1]}, [r0], r2
    vadd.i16        d6,  d8,  d3
    vld1.32         {d11[0]}, [r0], r2
    vsub.i16        d7,  d2,  d9
    sub             r0,  r0,  r2, lsl #2
    vadd.i16        q0,  q2,  q3
    vsub.i16        q1,  q2,  q3

    vrshr.s16       q0,  q0,  #6
    vrshr.s16       q1,  q1,  #6

    vaddw.u8        q0,  q0,  d10
    vaddw.u8        q1,  q1,  d11

    vqmovun.s16     d0,  q0
    vqmovun.s16     d1,  q1

    vst1.32         {d0[0]},  [r0], r2
    vst1.32         {d1[1]},  [r0], r2
    vst1.32         {d0[1]},  [r0], r2
    vst1.32         {d1[0]},  [r0], r2

    vpop            {d8-d13}
    bx              lr

/* void pacc_v7_h264_idct_dc_add_neon_d16(uint8_t *dst, int16_t *block, int stride)
 * Uses ONLY q0-q2 (d0-d5, caller-saved). */
    .align 2
    .global pacc_v7_h264_idct_dc_add_neon_d16
pacc_v7_h264_idct_dc_add_neon_d16:
    mov             r3,  #0
    vld1.16         {d2[], d3[]}, [r1]
    strh            r3,  [r1]
    vrshr.s16       q1,  q1,  #6
    vld1.32         {d0[0]},  [r0], r2
    vld1.32         {d0[1]},  [r0], r2
    vaddw.u8        q2,  q1,  d0
    vld1.32         {d1[0]},  [r0], r2
    vld1.32         {d1[1]},  [r0], r2
    vaddw.u8        q1,  q1,  d1
    vqmovun.s16     d0,  q2
    vqmovun.s16     d1,  q1
    sub             r0,  r0,  r2, lsl #2
    vst1.32         {d0[0]},  [r0], r2
    vst1.32         {d0[1]},  [r0], r2
    vst1.32         {d1[0]},  [r0], r2
    vst1.32         {d1[1]},  [r0], r2
    bx              lr

/* =========================================================================
 * 2. H.264 8-bit Chroma MC8 & MC4 (from libavcodec/arm/h264cmc_neon.S)
 *    Remapped: q8->q4 (d8,d9), q9->q5 (d10,d11), q10->q6 (d12,d13)
 *    Args: r0=dst, r1=src, r2=stride, r3=h, [sp,#0]=x, [sp,#4]=y
 * ========================================================================= */

.macro h264_chroma_mc8_d16 type
    .align 2
    .global pacc_v7_\type\()_h264_chroma_mc8_neon_d16
pacc_v7_\type\()_h264_chroma_mc8_neon_d16:
    push            {r4-r7, lr}         @ 20 bytes
    vpush           {d8-d13}            @ 48 bytes -> total 68 bytes
    ldr             r4,  [sp, #68]      @ x
    ldr             r5,  [sp, #72]      @ y
  .ifc \type,avg
    mov             lr,  r0
  .endif
    pld             [r1]
    pld             [r1, r2]

    muls            r7,  r4,  r5
    rsb             r6,  r7,  r5,  lsl #3
    rsb             r12, r7,  r4,  lsl #3
    sub             r4,  r7,  r4,  lsl #3
    sub             r4,  r4,  r5,  lsl #3
    add             r4,  r4,  #64

    beq             2f

    vdup.8          d0,  r4
    vdup.8          d1,  r12
    vld1.8          {d4, d5}, [r1], r2
    vdup.8          d2,  r6
    vdup.8          d3,  r7
    vext.8          d5,  d4,  d5,  #1

1:  vld1.8          {d6, d7}, [r1], r2
    vmull.u8        q4,  d4,  d0
    vmlal.u8        q4,  d5,  d1
    vext.8          d7,  d6,  d7,  #1
    vld1.8          {d4, d5}, [r1], r2
    vmlal.u8        q4,  d6,  d2
    pld             [r1]
    vext.8          d5,  d4,  d5,  #1
    vmlal.u8        q4,  d7,  d3
    vmull.u8        q5,  d6,  d0
    subs            r3,  r3,  #2
    vmlal.u8        q5,  d7,  d1
    vmlal.u8        q5,  d4,  d2
    vmlal.u8        q5,  d5,  d3
    pld             [r1, r2]
    vrshrn.u16      d8,  q4,  #6
    vrshrn.u16      d9,  q5,  #6
  .ifc \type,avg
    vld1.8          {d12}, [lr], r2
    vld1.8          {d13}, [lr], r2
    vrhadd.u8       q4,  q4,  q6
  .endif
    vst1.8          {d8},  [r0], r2
    vst1.8          {d9},  [r0], r2
    bgt             1b

    vpop            {d8-d13}
    pop             {r4-r7, pc}

2:  adds            r12, r12, r6
    vdup.8          d0,  r4
    beq             5f
    tst             r6,  r6
    vdup.8          d1,  r12
    beq             4f

    vld1.8          {d4}, [r1], r2
3:  vld1.8          {d6}, [r1], r2
    vmull.u8        q4,  d4,  d0
    vmlal.u8        q4,  d6,  d1
    vld1.8          {d4}, [r1], r2
    vmull.u8        q5,  d6,  d0
    vmlal.u8        q5,  d4,  d1
    pld             [r1]
    vrshrn.u16      d8,  q4,  #6
    vrshrn.u16      d9,  q5,  #6
    pld             [r1, r2]
  .ifc \type,avg
    vld1.8          {d12}, [lr], r2
    vld1.8          {d13}, [lr], r2
    vrhadd.u8       q4,  q4,  q6
  .endif
    subs            r3,  r3,  #2
    vst1.8          {d8},  [r0], r2
    vst1.8          {d9},  [r0], r2
    bgt             3b

    vpop            {d8-d13}
    pop             {r4-r7, pc}

4:  vld1.8          {d4, d5}, [r1], r2
    vld1.8          {d6, d7}, [r1], r2
    vext.8          d5,  d4,  d5,  #1
    vext.8          d7,  d6,  d7,  #1
    pld             [r1]
    subs            r3,  r3,  #2
    vmull.u8        q4,  d4,  d0
    vmlal.u8        q4,  d5,  d1
    vmull.u8        q5,  d6,  d0
    vmlal.u8        q5,  d7,  d1
    pld             [r1, r2]
    vrshrn.u16      d8,  q4,  #6
    vrshrn.u16      d9,  q5,  #6
  .ifc \type,avg
    vld1.8          {d12}, [lr], r2
    vld1.8          {d13}, [lr], r2
    vrhadd.u8       q4,  q4,  q6
  .endif
    vst1.8          {d8},  [r0], r2
    vst1.8          {d9},  [r0], r2
    bgt             4b

    vpop            {d8-d13}
    pop             {r4-r7, pc}

5:  vld1.8          {d4}, [r1], r2
    vld1.8          {d5}, [r1], r2
    pld             [r1]
    subs            r3,  r3,  #2
    vmull.u8        q4,  d4,  d0
    vmull.u8        q5,  d5,  d0
    pld             [r1, r2]
    vrshrn.u16      d8,  q4,  #6
    vrshrn.u16      d9,  q5,  #6
  .ifc \type,avg
    vld1.8          {d12}, [lr], r2
    vld1.8          {d13}, [lr], r2
    vrhadd.u8       q4,  q4,  q6
  .endif
    vst1.8          {d8},  [r0], r2
    vst1.8          {d9},  [r0], r2
    bgt             5b

    vpop            {d8-d13}
    pop             {r4-r7, pc}
.endm

h264_chroma_mc8_d16 put
h264_chroma_mc8_d16 avg

.macro h264_chroma_mc4_d16 type
    .align 2
    .global pacc_v7_\type\()_h264_chroma_mc4_neon_d16
pacc_v7_\type\()_h264_chroma_mc4_neon_d16:
    push            {r4-r7, lr}         @ 20 bytes
    vpush           {d8-d13}            @ 48 bytes -> total 68 bytes
    ldr             r4,  [sp, #68]      @ x
    ldr             r5,  [sp, #72]      @ y
  .ifc \type,avg
    mov             lr,  r0
  .endif
    pld             [r1]
    pld             [r1, r2]

    muls            r7,  r4,  r5
    rsb             r6,  r7,  r5,  lsl #3
    rsb             r12, r7,  r4,  lsl #3
    sub             r4,  r7,  r4,  lsl #3
    sub             r4,  r4,  r5,  lsl #3
    add             r4,  r4,  #64

    beq             2f

    vdup.8          d0,  r4
    vdup.8          d1,  r12
    vld1.8          {d4}, [r1], r2
    vdup.8          d2,  r6
    vdup.8          d3,  r7
    vext.8          d5,  d4,  d5,  #1
    vtrn.32         d4,  d5
    vtrn.32         d0,  d1
    vtrn.32         d2,  d3

1:  vld1.8          {d6}, [r1], r2
    vext.8          d7,  d6,  d7,  #1
    vtrn.32         d6,  d7
    vmull.u8        q4,  d4,  d0
    vmlal.u8        q4,  d6,  d2
    vld1.8          {d4}, [r1], r2
    vext.8          d5,  d4,  d5,  #1
    vtrn.32         d4,  d5
    pld             [r1]
    vmull.u8        q5,  d6,  d0
    vmlal.u8        q5,  d4,  d2
    vadd.i16        d8,  d8,  d9
    vadd.i16        d9,  d10, d11
    vrshrn.u16      d8,  q4,  #6
    subs            r3,  r3,  #2
    pld             [r1, r2]
  .ifc \type,avg
    vld1.32         {d12[0]}, [lr], r2
    vld1.32         {d12[1]}, [lr], r2
    vrhadd.u8       d8,  d8,  d12
  .endif
    vst1.32         {d8[0]},  [r0], r2
    vst1.32         {d8[1]},  [r0], r2
    bgt             1b

    vpop            {d8-d13}
    pop             {r4-r7, pc}

2:  adds            r12, r12, r6
    vdup.8          d0,  r4
    beq             5f
    tst             r6,  r6
    vdup.8          d1,  r12
    vtrn.32         d0,  d1
    beq             4f

    vld1.8          {d4}, [r1], r2
3:  vld1.8          {d5}, [r1], r2
    vtrn.32         d4,  d5
    vmull.u8        q4,  d4,  d0
    vld1.8          {d6}, [r1], r2
    vext.32         d4,  d4,  d6,  #1
    vmull.u8        q5,  d4,  d0
    vmov            d4,  d6
    vadd.i16        d8,  d8,  d9
    vadd.i16        d9,  d10, d11
    pld             [r1]
    vrshrn.u16      d8,  q4,  #6
  .ifc \type,avg
    vld1.32         {d12[0]}, [lr], r2
    vld1.32         {d12[1]}, [lr], r2
    vrhadd.u8       d8,  d8,  d12
  .endif
    subs            r3,  r3,  #2
    pld             [r1, r2]
    vst1.32         {d8[0]},  [r0], r2
    vst1.32         {d8[1]},  [r0], r2
    bgt             3b

    vpop            {d8-d13}
    pop             {r4-r7, pc}

4:  vld1.8          {d4}, [r1], r2
    vld1.8          {d6}, [r1], r2
    vext.8          d5,  d4,  d5,  #1
    vext.8          d7,  d6,  d7,  #1
    vtrn.32         d4,  d5
    vtrn.32         d6,  d7
    vmull.u8        q4,  d4,  d0
    vmull.u8        q5,  d6,  d0
    subs            r3,  r3,  #2
    vadd.i16        d8,  d8,  d9
    vadd.i16        d9,  d10, d11
    pld             [r1]
    vrshrn.u16      d8,  q4,  #6
  .ifc \type,avg
    vld1.32         {d12[0]}, [lr], r2
    vld1.32         {d12[1]}, [lr], r2
    vrhadd.u8       d8,  d8,  d12
  .endif
    pld             [r1]
    vst1.32         {d8[0]},  [r0], r2
    vst1.32         {d8[1]},  [r0], r2
    bgt             4b

    vpop            {d8-d13}
    pop             {r4-r7, pc}

5:  vld1.8          {d4}, [r1], r2
    vld1.8          {d5}, [r1], r2
    vtrn.32         d4,  d5
    vmull.u8        q4,  d4,  d0
    subs            r3,  r3,  #2
    pld             [r1]
    vrshrn.u16      d8,  q4,  #6
  .ifc \type,avg
    vld1.32         {d12[0]}, [lr], r2
    vld1.32         {d12[1]}, [lr], r2
    vrhadd.u8       d8,  d8,  d12
  .endif
    pld             [r1]
    vst1.32         {d8[0]},  [r0], r2
    vst1.32         {d8[1]},  [r0], r2
    bgt             5b

    vpop            {d8-d13}
    pop             {r4-r7, pc}
.endm

h264_chroma_mc4_d16 put
h264_chroma_mc4_d16 avg

/* =========================================================================
 * 3. AAC-LC / Audio Float DSP (from libavutil/arm/float_dsp_neon.S)
 *    Strictly q0-q5 (d0-d11) ONLY, softfp ABI (float mul in r2), alignment-safe.
 * ========================================================================= */

/* void pacc_v7_vector_fmul_neon_d16(float *dst, const float *s0, const float *s1, int len)
 * len is multiple of 4 (>= 4). Uses q0-q3 (caller-saved). */
    .align 2
    .global pacc_v7_vector_fmul_neon_d16
pacc_v7_vector_fmul_neon_d16:
    cmp             r3,  #0
    bxle            lr
1:  cmp             r3,  #8
    blt             2f
    vld1.32         {q0, q1}, [r1]!
    vld1.32         {q2, q3}, [r2]!
    vmul.f32        q0,  q0,  q2
    vmul.f32        q1,  q1,  q3
    vst1.32         {q0, q1}, [r0]!
    subs            r3,  r3,  #8
    bgt             1b
    bx              lr
2:  vld1.32         {q0}, [r1]!
    vld1.32         {q2}, [r2]!
    vmul.f32        q0,  q0,  q2
    vst1.32         {q0}, [r0]!
    subs            r3,  r3,  #4
    bgt             2b
    bx              lr

/* void pacc_v7_vector_fmac_scalar_neon_d16(float *dst, const float *src, float mul, int len)
 * softfp: r0=dst, r1=src, r2=mul(bits), r3=len. Uses q0-q2 (caller-saved). */
    .align 2
    .global pacc_v7_vector_fmac_scalar_neon_d16
pacc_v7_vector_fmac_scalar_neon_d16:
    cmp             r3,  #0
    bxle            lr
    vdup.32         q2,  r2
1:  vld1.32         {q0}, [r1]!
    vld1.32         {q1}, [r0]
    vmla.f32        q1,  q0,  q2
    vst1.32         {q1}, [r0]!
    subs            r3,  r3,  #4
    bgt             1b
    bx              lr

/* void pacc_v7_vector_fmul_scalar_neon_d16(float *dst, const float *src, float mul, int len)
 * softfp: r0=dst, r1=src, r2=mul(bits), r3=len. Uses q0-q2 (caller-saved). */
    .align 2
    .global pacc_v7_vector_fmul_scalar_neon_d16
pacc_v7_vector_fmul_scalar_neon_d16:
    cmp             r3,  #0
    bxle            lr
    vdup.32         q2,  r2
1:  cmp             r3,  #8
    blt             2f
    vld1.32         {q0, q1}, [r1]!
    vmul.f32        q0,  q0,  q2
    vmul.f32        q1,  q1,  q2
    vst1.32         {q0, q1}, [r0]!
    subs            r3,  r3,  #8
    bgt             1b
    bx              lr
2:  vld1.32         {q0}, [r1]!
    vmul.f32        q0,  q0,  q2
    vst1.32         {q0}, [r0]!
    subs            r3,  r3,  #4
    bgt             2b
    bx              lr

/* void pacc_v7_vector_fmul_window_neon_d16(float *dst, const float *src0,
 *                                          const float *src1, const float *win, int len)
 * len is multiple of 4 (>= 4). Uses q0-q5 (saves/restores d8-d11). */
    .align 2
    .global pacc_v7_vector_fmul_window_neon_d16
pacc_v7_vector_fmul_window_neon_d16:
    push            {r4-r6, lr}         @ 16 bytes
    vpush           {d8-d11}            @ 32 bytes -> total 48 bytes
    ldr             r6,  [sp, #48]      @ r6 = len
    cmp             r6,  #0
    ble             .Lwin_done

    sub             r4,  r6,  #4        @ len - 4
    add             r4,  r2,  r4, lsl #2 @ r4 = src1 + (len - 4)
    lsl             r5,  r6,  #1        @ 2 * len
    sub             r5,  r5,  #4        @ 2 * len - 4
    add             r12, r0,  r5, lsl #2 @ r12 = dst + (2*len - 4)
    add             r5,  r3,  r5, lsl #2 @ r5  = win + (2*len - 4)
    mov             r2,  #-16

.Lwin_loop:
    vld1.32         {q0}, [r1]!
    vld1.32         {q1}, [r4], r2
    vld1.32         {q2}, [r3]!
    vld1.32         {q3}, [r5], r2

    vrev64.32       q1,  q1
    vswp            d2,  d3
    vrev64.32       q3,  q3
    vswp            d6,  d7

    vmul.f32        q4,  q0,  q3
    vmls.f32        q4,  q1,  q2
    vmul.f32        q5,  q0,  q2
    vmla.f32        q5,  q1,  q3

    vrev64.32       q5,  q5
    vswp            d10, d11

    vst1.32         {q4}, [r0]!
    vst1.32         {q5}, [r12], r2
    subs            r6,  r6,  #4
    bgt             .Lwin_loop

.Lwin_done:
    vpop            {d8-d11}
    pop             {r4-r6, pc}

/* void pacc_v7_vector_fmul_add_neon_d16(float *dst, const float *s0, const float *s1,
 *                                       const float *s2, int len)
 * len is multiple of 4 (>= 4). Uses q0-q2 (caller-saved). */
    .align 2
    .global pacc_v7_vector_fmul_add_neon_d16
pacc_v7_vector_fmul_add_neon_d16:
    ldr             r12, [sp, #0]
    cmp             r12, #0
    bxle            lr
1:  vld1.32         {q0}, [r1]!
    vld1.32         {q1}, [r2]!
    vld1.32         {q2}, [r3]!
    vmla.f32        q2,  q0,  q1
    vst1.32         {q2}, [r0]!
    subs            r12, r12, #4
    bgt             1b
    bx              lr

/* void pacc_v7_vector_fmul_reverse_neon_d16(float *dst, const float *s0, const float *s1, int len)
 * len is multiple of 4 (>= 4). Uses q0-q1 (caller-saved). */
    .align 2
    .global pacc_v7_vector_fmul_reverse_neon_d16
pacc_v7_vector_fmul_reverse_neon_d16:
    cmp             r3,  #0
    bxle            lr
    add             r2,  r2,  r3, lsl #2
    sub             r2,  r2,  #16
    mov             r12, #-16
1:  vld1.32         {q0}, [r1]!
    vld1.32         {q1}, [r2], r12
    vrev64.32       q1,  q1
    vswp            d2,  d3
    vmul.f32        q0,  q0,  q1
    vst1.32         {q0}, [r0]!
    subs            r3,  r3,  #4
    bgt             1b
    bx              lr

/* void pacc_v7_butterflies_float_neon_d16(float *v1, float *v2, int len)
 * len is multiple of 4 (>= 4). Uses q0-q2 (caller-saved). */
    .align 2
    .global pacc_v7_butterflies_float_neon_d16
pacc_v7_butterflies_float_neon_d16:
    cmp             r2,  #0
    bxle            lr
1:  vld1.32         {q0}, [r0]
    vld1.32         {q1}, [r1]
    vsub.f32        q2,  q0,  q1
    vadd.f32        q1,  q0,  q1
    vst1.32         {q2}, [r1]!
    vst1.32         {q1}, [r0]!
    subs            r2,  r2,  #4
    bgt             1b
    bx              lr
