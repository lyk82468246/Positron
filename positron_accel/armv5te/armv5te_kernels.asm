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

	END
