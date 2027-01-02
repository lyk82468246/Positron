; positron_accel/armv5te/armv5te_kernels.asm
; ARMv5TE / XScale assembly kernels (SMULBB / SMLABB / QADD / CLZ / PLD / UMLAL)
; Assembled with VS2008 armasm.exe -CPU XSCALE -32
; WinCE ARM/Thumb interworking safe (bx lr, preserves r4-r11).

	AREA |.text|, CODE, READONLY, ALIGN=2
	CODE32

	EXPORT pacc_v5_isa_probe_asm
	EXPORT pacc_v5_mpi_mul_hlp_asm
	EXPORT pacc_v5_premultiply_rgba_to_bgra_asm
	EXPORT pacc_v5_blend_premul_bgra_over_asm
	EXPORT pacc_v5_yuv420_to_rgb565_pair_asm
	EXPORT pacc_v5_add_pixels_clamped_asm
	EXPORT pacc_v5_simple_idct_asm
	EXPORT pacc_v5_simple_idct_put_asm
	EXPORT pacc_v5_simple_idct_add_asm

; int pacc_v5_isa_probe_asm(void)
; Executes ARMv5TE-only SMULBB, SMLABB, QADD, CLZ, PLD and verifies exact output.
; On ARMv4I (ARM920T emulator), traps with EXCEPTION_ILLEGAL_INSTRUCTION.
pacc_v5_isa_probe_asm PROC
	pld     [sp]
	ldr     r0, =1234
	ldr     r1, =-567
	smulbb  r2, r0, r1              ; r2 = -699678
	ldr     r3, =1000000
	smlabb  r2, r0, r1, r3          ; r2 = 300322
	qadd    r2, r2, r3              ; r2 = 1300322
	mov     r1, #0x00100000
	clz     r1, r1                  ; r1 = 11
	add     r2, r2, r1              ; r2 = 1300333
	ldr     r3, =1300333
	cmp     r2, r3
	moveq   r0, #1
	movne   r0, #0
	bx      lr
	ENDP

; void pacc_v5_mpi_mul_hlp_asm(size_t count, const unsigned int *src,
;                              unsigned int *dst, unsigned int scalar)
; r0 = count, r1 = src, r2 = dst, r3 = scalar
pacc_v5_mpi_mul_hlp_asm PROC
	stmfd   sp!, {r4-r7, lr}
	mov     r4, #0                  ; r4 = carry

mpi_loop4
	cmp     r0, #4
	blt     mpi_tail
	pld     [r1, #32]
	pld     [r2, #32]

	; Limb 0
	ldr     r5, [r1], #4
	ldr     r6, [r2]
	mov     r7, #0
	adds    r6, r6, r4
	adc     r7, r7, #0
	umlal   r6, r7, r5, r3
	str     r6, [r2], #4
	mov     r4, r7

	; Limb 1
	ldr     r5, [r1], #4
	ldr     r6, [r2]
	mov     r7, #0
	adds    r6, r6, r4
	adc     r7, r7, #0
	umlal   r6, r7, r5, r3
	str     r6, [r2], #4
	mov     r4, r7

	; Limb 2
	ldr     r5, [r1], #4
	ldr     r6, [r2]
	mov     r7, #0
	adds    r6, r6, r4
	adc     r7, r7, #0
	umlal   r6, r7, r5, r3
	str     r6, [r2], #4
	mov     r4, r7

	; Limb 3
	ldr     r5, [r1], #4
	ldr     r6, [r2]
	mov     r7, #0
	adds    r6, r6, r4
	adc     r7, r7, #0
	umlal   r6, r7, r5, r3
	str     r6, [r2], #4
	mov     r4, r7

	subs    r0, r0, #4
	bne     mpi_loop4
	b       mpi_carry

mpi_tail
	cmp     r0, #0
	beq     mpi_carry
mpi_loop1
	ldr     r5, [r1], #4
	ldr     r6, [r2]
	mov     r7, #0
	adds    r6, r6, r4
	adc     r7, r7, #0
	umlal   r6, r7, r5, r3
	str     r6, [r2], #4
	mov     r4, r7
	subs    r0, r0, #1
	bne     mpi_loop1

mpi_carry
	cmp     r4, #0
	beq     mpi_done
mpi_carry_loop
	ldr     r6, [r2]
	adds    r6, r6, r4
	str     r6, [r2], #4
	mov     r4, #0
	adc     r4, r4, #0
	cmp     r4, #0
	bne     mpi_carry_loop

mpi_done
	ldmfd   sp!, {r4-r7, lr}
	bx      lr
	ENDP

; void pacc_v5_premultiply_rgba_to_bgra_asm(unsigned char *dst_bgra,
;                                           const unsigned char *src_rgba,
;                                           int pixel_count)
; r0 = dst_bgra, r1 = src_rgba, r2 = pixel_count
pacc_v5_premultiply_rgba_to_bgra_asm PROC
	stmfd   sp!, {r4-r7, lr}
	cmp     r2, #0
	ble     premul_done

premul_loop
	pld     [r1, #32]
	ldrb    r3, [r1, #3]            ; r3 = alpha
	cmp     r3, #0
	beq     premul_zero
	cmp     r3, #255
	beq     premul_opaque

	ldrb    r4, [r1, #2]            ; B
	ldrb    r5, [r1, #1]            ; G
	ldrb    r6, [r1, #0]            ; R

	smulbb  r4, r4, r3
	add     r4, r4, #128
	add     r4, r4, r4, lsr #8
	mov     r4, r4, lsr #8

	smulbb  r5, r5, r3
	add     r5, r5, #128
	add     r5, r5, r5, lsr #8
	mov     r5, r5, lsr #8

	smulbb  r6, r6, r3
	add     r6, r6, #128
	add     r6, r6, r6, lsr #8
	mov     r6, r6, lsr #8

	strb    r4, [r0, #0]
	strb    r5, [r0, #1]
	strb    r6, [r0, #2]
	strb    r3, [r0, #3]
	add     r1, r1, #4
	add     r0, r0, #4
	subs    r2, r2, #1
	bne     premul_loop
	b       premul_done

premul_zero
	mov     r4, #0
	strb    r4, [r0, #0]
	strb    r4, [r0, #1]
	strb    r4, [r0, #2]
	strb    r4, [r0, #3]
	add     r1, r1, #4
	add     r0, r0, #4
	subs    r2, r2, #1
	bne     premul_loop
	b       premul_done

premul_opaque
	ldrb    r4, [r1, #2]            ; B
	ldrb    r5, [r1, #1]            ; G
	ldrb    r6, [r1, #0]            ; R
	strb    r4, [r0, #0]
	strb    r5, [r0, #1]
	strb    r6, [r0, #2]
	strb    r3, [r0, #3]
	add     r1, r1, #4
	add     r0, r0, #4
	subs    r2, r2, #1
	bne     premul_loop

premul_done
	ldmfd   sp!, {r4-r7, lr}
	bx      lr
	ENDP

; void pacc_v5_blend_premul_bgra_over_asm(unsigned char *dst_bgra,
;                                         const unsigned char *src_bgra,
;                                         int pixel_count)
; r0 = dst_bgra, r1 = src_bgra, r2 = pixel_count
pacc_v5_blend_premul_bgra_over_asm PROC
	stmfd   sp!, {r4-r8, lr}
	cmp     r2, #0
	ble     blend_done

blend_loop
	pld     [r1, #32]
	pld     [r0, #32]
	ldrb    r3, [r1, #3]            ; r3 = sa
	cmp     r3, #0
	beq     blend_skip
	cmp     r3, #255
	beq     blend_copy

	rsb     r8, r3, #255            ; r8 = inv = 255 - sa

	; B
	ldrb    r4, [r0, #0]
	ldrb    r5, [r1, #0]
	smulbb  r4, r4, r8
	add     r4, r4, #128
	add     r4, r4, r4, lsr #8
	add     r4, r5, r4, lsr #8
	cmp     r4, #255
	movgt   r4, #255
	strb    r4, [r0, #0]

	; G
	ldrb    r4, [r0, #1]
	ldrb    r5, [r1, #1]
	smulbb  r4, r4, r8
	add     r4, r4, #128
	add     r4, r4, r4, lsr #8
	add     r4, r5, r4, lsr #8
	cmp     r4, #255
	movgt   r4, #255
	strb    r4, [r0, #1]

	; R
	ldrb    r4, [r0, #2]
	ldrb    r5, [r1, #2]
	smulbb  r4, r4, r8
	add     r4, r4, #128
	add     r4, r4, r4, lsr #8
	add     r4, r5, r4, lsr #8
	cmp     r4, #255
	movgt   r4, #255
	strb    r4, [r0, #2]

	mov     r4, #255
	strb    r4, [r0, #3]
	add     r1, r1, #4
	add     r0, r0, #4
	subs    r2, r2, #1
	bne     blend_loop
	b       blend_done

blend_copy
	ldrb    r4, [r1, #0]
	ldrb    r5, [r1, #1]
	ldrb    r6, [r1, #2]
	strb    r4, [r0, #0]
	strb    r5, [r0, #1]
	strb    r6, [r0, #2]
	strb    r3, [r0, #3]
blend_skip
	add     r1, r1, #4
	add     r0, r0, #4
	subs    r2, r2, #1
	bne     blend_loop

blend_done
	ldmfd   sp!, {r4-r8, lr}
	bx      lr
	ENDP

; Two adjacent pixels on each of up to two rows; the C wrapper handles tails.
; r0/r1 = Y rows, r2/r3 = RGB565 rows; stack = U, V, count (1/2), full_range.
; Chroma products are shared by the whole 2x2 block. Only byte input loads.
pacc_v5_yuv420_to_rgb565_pair_asm PROC
	stmfd   sp!, {r4-r11, lr}
	sub     sp, sp, #12
	mov     r4, r0
	mov     r5, r1
	mov     r6, r2
	mov     r7, r3
	ldr     r0, [sp, #48]
	ldr     r1, [sp, #52]
	sub     r0, r0, #128
	sub     r1, r1, #128
	ldr     r2, [sp, #60]
	cmp     r2, #0
	beq     yuv_limited
	ldr     r2, =359
	smulbb  r8, r1, r2
	mvn     r2, #87
	smulbb  r9, r0, r2
	mvn     r2, #182
	smlabb  r9, r1, r2, r9
	ldr     r2, =454
	smulbb  r10, r0, r2
	mov     r11, #256
	mov     r12, #128
	b       yuv_start
yuv_limited
	ldr     r2, =409
	smulbb  r8, r1, r2
	mvn     r2, #99
	smulbb  r9, r0, r2
	mvn     r2, #207
	smlabb  r9, r1, r2, r9
	ldr     r2, =516
	smulbb  r10, r0, r2
	ldr     r11, =298
	ldr     r12, =-4640             ; 128 - 16*298
yuv_start
	str     r12, [sp]
	ldr     r3, [sp, #56]
yuv_pixel
	pld     [r4, #16]
	ldrb    r0, [r4], #1
	ldr     r12, [sp]
	smlabb  r0, r0, r11, r12
	add     r1, r0, r8
	movs    r1, r1, asr #8
	movmi   r1, #0
	cmp     r1, #255
	movgt   r1, #255
	add     r2, r0, r9
	movs    r2, r2, asr #8
	movmi   r2, #0
	cmp     r2, #255
	movgt   r2, #255
	add     r0, r0, r10
	movs    r0, r0, asr #8
	movmi   r0, #0
	cmp     r0, #255
	movgt   r0, #255
	and     r1, r1, #0xf8
	and     r2, r2, #0xfc
	mov     r1, r1, lsl #8
	orr     r1, r1, r2, lsl #3
	orr     r1, r1, r0, lsr #3
	strh    r1, [r6], #2
	subs    r3, r3, #1
	bne     yuv_pixel
	cmp     r5, #0
	beq     yuv_done
	mov     r4, r5
	mov     r6, r7
	mov     r5, #0
	ldr     r3, [sp, #56]
	b       yuv_pixel
yuv_done
	add     sp, sp, #12
	ldmfd   sp!, {r4-r11, lr}
	bx      lr
	ENDP
	LTORG

; Exact 8x8 add. Pixels and signed stride need not be aligned.
pacc_v5_add_pixels_clamped_asm PROC
	stmfd   sp!, {r4-r6, lr}
	mov     r4, #8
	sub     r2, r2, #8
add_pixels_row
	pld     [r0, #16]
	pld     [r1]
	mov     r5, #8
add_pixels_pixel
	ldrsh   r3, [r0], #2
	ldrb    r6, [r1]
	adds    r3, r3, r6
	movmi   r3, #0
	cmp     r3, #255
	movgt   r3, #255
	strb    r3, [r1], #1
	subs    r5, r5, #1
	bne     add_pixels_pixel
	add     r1, r1, r2
	subs    r4, r4, #1
	bne     add_pixels_row
	ldmfd   sp!, {r4-r6, lr}
	bx      lr
	ENDP

; IDCT butterfly derived from FFmpeg 3.4.14 simple_idct_armv5te.S.
; Copyright (c) 2001 Michael Niedermayer, (c) 2006 Mans Rullgard.
; LGPL v2.1 or later; see third_party/ffmpeg-3.4.14/COPYING.LGPLv2.1.
; W1..W7 = 22725,21407,19266,16383,12873,8867,4520.
; Replace upstream word/doubleword accesses with halfwords: short* alignment
; suffices even when CP15 alignment checking is enabled. NONE permutation.
	MACRO
	V5_LOAD_PAIR $dst, $tmp, $offset, $step
	ldrh    $dst, [r0, #($offset)]
	ldrh    $tmp, [r0, #($offset+$step)]
	orr     $dst, $dst, $tmp, lsl #16
	MEND

	MACRO
	V5_IDCT_1D $name, $step, $shift
$name PROC
	str     lr, [sp, #-4]!
	pld     [r0]
	V5_LOAD_PAIR r4, r12, (4*$step), $step
	V5_LOAD_PAIR r5, r12, (6*$step), $step
	V5_LOAD_PAIR r2, r12, 0, $step
	V5_LOAD_PAIR r3, r12, (2*$step), $step
	IF $step = 2
	orrs    r4, r4, r5
	cmpeq   r4, r3
	cmpeq   r4, r2, lsr #16
	beq     %FT10
	mov     r4, #1024               ; row rounding, shift 11
	ldr     r12, =16383
	smlabb  r4, r12, r2, r4
	ELSE
	mov     r4, r2, lsl #16
	mov     r4, r4, asr #16
	add     r4, r4, #32             ; floor(2^19/W4), column rounding
	rsb     r4, r4, r4, lsl #14     ; full-width W4*(col[0]+32)
	ENDIF
	ldr     r12, =0x22a3539f        ; W26 = W2 | W6<<16
	smultb  r1, r12, r3
	smulbb  lr, r12, r3
	add     r5, r4, r1
	sub     r6, r4, r1
	sub     r7, r4, lr
	add     r4, r4, lr
	ldr     r12, =0x4b4258c5        ; W13 = W1 | W3<<16
	ldr     lr, =0x11a83249         ; W57 = W5 | W7<<16
	smulbt  r8, r12, r2
	smultt  r9, lr, r3
	smlatt  r8, r12, r3, r8
	smultt  r1, r12, r2
	smulbt  r10, lr, r2
	sub     r9, r9, r1
	smulbt  r1, r12, r3
	smultt  r11, lr, r2
	sub     r10, r10, r1
	smulbt  r1, lr, r3
	sub     r11, r11, r1
	V5_LOAD_PAIR r2, r1, (4*$step), $step
	V5_LOAD_PAIR r3, r1, (6*$step), $step
	orrs    r1, r2, r3
	beq     %FT20
	smlabt  r8, lr, r2, r8
	smlabt  r9, r12, r2, r9
	smlatt  r8, lr, r3, r8
	smlabt  r9, lr, r3, r9
	smlatt  r10, lr, r2, r10
	smlatt  r11, r12, r2, r11
	smulbt  r1, r12, r3
	smlatt  r10, r12, r3, r10
	sub     r11, r11, r1
	ldr     r12, =0x22a3539f
	ldr     r1, =16383
	smulbb  r1, r1, r2
	smultb  lr, r12, r3
	add     r4, r4, r1
	add     r4, r4, lr
	add     r7, r7, r1
	sub     r7, r7, lr
	smulbb  lr, r12, r3
	sub     r5, r5, r1
	sub     r5, r5, lr
	sub     r6, r6, r1
	add     r6, r6, lr
20
	add     r1, r4, r8
	mov     r1, r1, asr #$shift
	strh    r1, [r0]
	sub     r1, r5, r9
	mov     r1, r1, asr #$shift
	strh    r1, [r0, #(1*$step)]
	add     r1, r6, r10
	mov     r1, r1, asr #$shift
	strh    r1, [r0, #(2*$step)]
	add     r1, r7, r11
	mov     r1, r1, asr #$shift
	strh    r1, [r0, #(3*$step)]
	sub     r1, r7, r11
	mov     r1, r1, asr #$shift
	strh    r1, [r0, #(4*$step)]
	sub     r1, r6, r10
	mov     r1, r1, asr #$shift
	strh    r1, [r0, #(5*$step)]
	add     r1, r5, r9
	mov     r1, r1, asr #$shift
	strh    r1, [r0, #(6*$step)]
	sub     r1, r4, r8
	mov     r1, r1, asr #$shift
	strh    r1, [r0, #(7*$step)]
	b       %FT30
	IF $step = 2
10
	mov     r2, r2, lsl #3         ; exact DC shortcut, including short wrap
	strh    r2, [r0]
	strh    r2, [r0, #2]
	strh    r2, [r0, #4]
	strh    r2, [r0, #6]
	strh    r2, [r0, #8]
	strh    r2, [r0, #10]
	strh    r2, [r0, #12]
	strh    r2, [r0, #14]
	ENDIF
30
	ldr     lr, [sp], #4
	bx      lr
	ENDP
	MEND

	V5_IDCT_1D v5_idct_row, 2, 11
	LTORG
	V5_IDCT_1D v5_idct_col, 16, 20
	LTORG

pacc_v5_simple_idct_asm PROC
	stmfd   sp!, {r4-r11, lr}
	sub     sp, sp, #12            ; 48-byte, 8-aligned public call frame
	str     r0, [sp]
	mov     r1, #8
	str     r1, [sp, #4]
idct_rows
	bl      v5_idct_row
	add     r0, r0, #16
	ldr     r1, [sp, #4]
	subs    r1, r1, #1
	str     r1, [sp, #4]
	bne     idct_rows
	ldr     r0, [sp]
	mov     r1, #8
	str     r1, [sp, #4]
idct_cols
	bl      v5_idct_col
	add     r0, r0, #2
	ldr     r1, [sp, #4]
	subs    r1, r1, #1
	str     r1, [sp, #4]
	bne     idct_cols
	add     sp, sp, #12
	ldmfd   sp!, {r4-r11, lr}
	bx      lr
	ENDP

; Column results after >>20 always fit short; final clipping stays byte-safe.
; Like the upstream routines, the block is scratch, not preserved or cleared.
pacc_v5_simple_idct_put_asm PROC
	stmfd   sp!, {r4-r6, lr}
	mov     r4, r0
	mov     r5, r1
	mov     r6, r2
	mov     r0, r2
	bl      pacc_v5_simple_idct_asm
	mov     r0, r6
	mov     r1, r4
	sub     r2, r5, #8
	mov     r4, #8
idct_put_row
	mov     r5, #8
idct_put_pixel
	ldrsh   r3, [r0], #2
	cmp     r3, #0
	movlt   r3, #0
	cmp     r3, #255
	movgt   r3, #255
	strb    r3, [r1], #1
	subs    r5, r5, #1
	bne     idct_put_pixel
	add     r1, r1, r2
	subs    r4, r4, #1
	bne     idct_put_row
	ldmfd   sp!, {r4-r6, lr}
	bx      lr
	ENDP

pacc_v5_simple_idct_add_asm PROC
	stmfd   sp!, {r4-r6, lr}
	mov     r4, r0
	mov     r5, r1
	mov     r6, r2
	mov     r0, r2
	bl      pacc_v5_simple_idct_asm
	mov     r0, r6
	mov     r1, r4
	mov     r2, r5
	bl      pacc_v5_add_pixels_clamped_asm
	ldmfd   sp!, {r4-r6, lr}
	bx      lr
	ENDP
	END
