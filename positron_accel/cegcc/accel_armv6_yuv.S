/*
 * positron_accel/cegcc/accel_armv6_yuv.S
 *
 * Hand-written full-row-pair ARMv6 integer assembly for YUV420 (I420) -> RGB565.
 * Shared by both positron_accel_armv6.dll (no-FPU ARM11 / H-21) and
 * positron_accel_armv6_vfp.dll (ARM11 + VFP11 / EC T820).
 *
 * STRICT RULES:
 *   - Pure ARMv6 integer instructions ONLY (usat, smulbb, smlabb, pld).
 *   - ZERO VFP, ZERO NEON, ZERO RBIT, ZERO setend.
 *   - Alignment-safe under CP15 A=1 (byte loads for Y/U/V, strh for RGB565).
 *   - Bit-exact match to pacc_c_yuv420_to_rgb565 for both limited & full range.
 */

    .syntax unified
    .arm
    .text

    .macro pacc_v6_pack_rgb565 yv, dstptr
    add         r1, \yv, r11
    usat        r1, #8, r1, asr #8
    add         r2, \yv, r12
    usat        r2, #8, r2, asr #8
    add         \yv, \yv, lr
    usat        \yv, #8, \yv, asr #8
    and         r1, r1, #0xF8
    and         r2, r2, #0xFC
    mov         r1, r1, lsl #8
    orr         r1, r1, r2, lsl #3
    orr         \yv, r1, \yv, lsr #3
    strh        \yv, [\dstptr], #2
    .endm

/*
 * void pacc_v6_yuv420_to_rgb565_rowpair_asm(
 *         unsigned short *d0, unsigned short *d1,
 *         const unsigned char *y0, const unsigned char *y1,
 *         const unsigned char *u, const unsigned char *v,
 *         int pairs, int full_range);
 *
 * r0=d0, r1=d1, r2=y0, r3=y1
 * stack on entry: [sp,#0]=u, [sp,#4]=v, [sp,#8]=pairs, [sp,#12]=full_range
 */
    .align 2
    .global pacc_v6_yuv420_to_rgb565_rowpair_asm
pacc_v6_yuv420_to_rgb565_rowpair_asm:
    push        {r4-r11, lr}            @ 36 bytes
    sub         sp, sp, #16             @ total 52 bytes
    mov         r4, r0                  @ r4 = d0
    mov         r5, r1                  @ r5 = d1
    mov         r6, r2                  @ r6 = y0
    mov         r7, r3                  @ r7 = y1
    ldr         r8, [sp, #52]           @ r8 = u
    ldr         r9, [sp, #56]           @ r9 = v
    ldr         r10, [sp, #60]          @ r10 = pairs
    ldr         r0, [sp, #64]           @ r0 = full_range
    cmp         r10, #0
    ble         .Lyuv_done
    cmp         r0, #0
    bne         .Lyuv_full_setup

    /* BT.601 limited range: c_y=298, y_const=128-16*298=-4640,
     * c_vr=409, c_ug=-100, c_vg=-208, c_ub=516 */
    ldr         r0, =298
    ldr         r1, =-4640
    ldr         r2, =409
    mvn         r3, #207                @ -208
    stmia       sp, {r0-r3}

.Lyuv_lim_loop:
    pld         [r6, #32]
    ldrb        r0, [r8], #1            @ u
    ldrb        r1, [r9], #1            @ v
    sub         r0, r0, #128            @ d = u - 128
    sub         r1, r1, #128            @ e = v - 128
    ldr         r2, [sp, #8]            @ 409
    ldr         r3, [sp, #12]           @ -208
    smulbb      r11, r1, r2             @ r_off = 409 * e
    smulbb      r12, r1, r3             @ -208 * e
    mvn         r2, #99                 @ -100
    smlabb      r12, r0, r2, r12        @ g_off = -100 * d - 208 * e
    mov         lr, r0, lsl #9
    add         lr, lr, r0, lsl #2      @ b_off = 516 * d = (512 + 4) * d

    /* Row 0: 2 pixels */
    ldmia       sp, {r2, r3}            @ r2 = 298, r3 = -4640
    ldrb        r0, [r6], #1
    ldrb        r1, [r6], #1
    smlabb      r0, r0, r2, r3          @ yv0
    smlabb      r3, r1, r2, r3          @ yv1
    pacc_v6_pack_rgb565 r0, r4
    pacc_v6_pack_rgb565 r3, r4

    /* Row 1 (if y1 != NULL): 2 pixels */
    cmp         r7, #0
    beq         .Lyuv_lim_next
    pld         [r7, #32]
    ldmia       sp, {r2, r3}            @ r2 = 298, r3 = -4640
    ldrb        r0, [r7], #1
    ldrb        r1, [r7], #1
    smlabb      r0, r0, r2, r3          @ yv0
    smlabb      r3, r1, r2, r3          @ yv1
    pacc_v6_pack_rgb565 r0, r5
    pacc_v6_pack_rgb565 r3, r5

.Lyuv_lim_next:
    subs        r10, r10, #1
    bne         .Lyuv_lim_loop
    b           .Lyuv_done

.Lyuv_full_setup:
    /* BT.601 full range: yv = (y << 8) + 128,
     * c_vr=359, c_ug=-88, c_vg=-183, c_ub=454 */
    ldr         r0, =359
    mvn         r1, #87                 @ -88
    mvn         r2, #182                @ -183
    ldr         r3, =454
    stmia       sp, {r0-r3}

.Lyuv_full_loop:
    pld         [r6, #32]
    ldrb        r0, [r8], #1            @ u
    ldrb        r1, [r9], #1            @ v
    sub         r0, r0, #128            @ d = u - 128
    sub         r1, r1, #128            @ e = v - 128
    ldr         r2, [sp, #0]            @ 359
    ldr         r3, [sp, #4]            @ -88
    smulbb      r11, r1, r2             @ r_off = 359 * e
    smulbb      r12, r0, r3             @ -88 * d
    ldr         r2, [sp, #8]            @ -183
    ldr         r3, [sp, #12]           @ 454
    smlabb      r12, r1, r2, r12        @ g_off = -88 * d - 183 * e
    smulbb      lr, r0, r3              @ b_off = 454 * d

    /* Row 0: 2 pixels */
    ldrb        r0, [r6], #1
    ldrb        r3, [r6], #1
    mov         r0, r0, lsl #8
    add         r0, r0, #128
    mov         r3, r3, lsl #8
    add         r3, r3, #128
    pacc_v6_pack_rgb565 r0, r4
    pacc_v6_pack_rgb565 r3, r4

    /* Row 1 (if y1 != NULL): 2 pixels */
    cmp         r7, #0
    beq         .Lyuv_full_next
    pld         [r7, #32]
    ldrb        r0, [r7], #1
    ldrb        r3, [r7], #1
    mov         r0, r0, lsl #8
    add         r0, r0, #128
    mov         r3, r3, lsl #8
    add         r3, r3, #128
    pacc_v6_pack_rgb565 r0, r5
    pacc_v6_pack_rgb565 r3, r5

.Lyuv_full_next:
    subs        r10, r10, #1
    bne         .Lyuv_full_loop

.Lyuv_done:
    add         sp, sp, #16
    pop         {r4-r11, pc}
