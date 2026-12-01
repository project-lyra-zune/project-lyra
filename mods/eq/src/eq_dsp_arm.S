#include "eq_dsp.h"

.syntax unified
.arch armv4t
.arm
.text
.p2align 2

/* (Q14 stereo buffer + channel, nonzero frames, history, coefficients).
   All five coefficients and all four delays stay in registers. */
.global eq_dsp_band_a32
eq_dsp_band_a32:
    stmdb   sp!, {r2, r4-r11, lr}
    ldmia   r2, {r9-r12}              @ x1, x2, y1, y2
    ldmia   r3, {r4-r8}               @ b0, b1, b2, f1, f2
    rsb     lr, r5, #0
    cmp     r7, lr
    beq     .Lband_shared

/* LSR puts the rounding bit in carry. If rounding crosses either clamp
   threshold from below, the rounded value already equals that threshold. */
.macro round_q29 lo, hi, dest
    movs    \dest, \lo, lsr #29
    adc     \dest, \dest, \hi, lsl #3
.endm

.macro narrow lo, hi, dest
#ifdef EQ_PROBE_029
    round_q29 \lo, \hi, \dest
#else
    adds    \lo, \lo, #0x10000000
    adc     \hi, \hi, #0
    mov     \dest, \hi, lsl #3
    orr     \dest, \dest, \lo, lsr #29
#endif
    cmp     \hi, #0x08000000
    movge   \dest, #0x40000000
    cmnlt   \hi, #0x08000000
    movmi   \dest, #0xc0000000
.endm

/* Each step replaces the older x and y delay registers. In the second
   step of the pair their roles swap, so there are no delay shuffle moves. */
.macro band_step shared, x1, x2, y1, y2
#ifdef EQ_PROBE_029
    smull   r2, r3, r6, \x2
    ldr     \x2, [r0]
    smlal   r2, r3, r8, \y2
    smlal   r2, r3, r4, \x2
#else
    smull   r2, r3, \x2, r6
    ldr     \x2, [r0]
    smlal   r2, r3, \y2, r8
    smlal   r2, r3, \x2, r4
#endif
    .if \shared
    /* b1 == -f1. The Q14 work limit lets y1 - x1 reach +2^31
       exactly. Repair that signed overflow by adding f1 * 2^32. */
    subs    r5, \y1, \x1
#ifdef EQ_PROBE_029
    smlal   r2, r3, r7, r5          @ ARM7 can terminate on a small difference
#else
    smlal   r2, r3, r5, r7
#endif
    addvs   r3, r3, r7
    .else
#ifdef EQ_PROBE_029
    smlal   r2, r3, r5, \x1
    smlal   r2, r3, r7, \y1
#else
    smlal   r2, r3, \x1, r5
    smlal   r2, r3, \y1, r7
#endif
    .endif
    narrow  r2, r3, \y2
    str     \y2, [r0], #8
.endm

.macro band_loop shared
#ifdef EQ_PROBE_029
    subs    r1, r1, #2
#else
    cmp     r1, #2
#endif
    blo     2f
#ifdef EQ_PROBE_029
    .p2align 5
#endif
1:
    band_step \shared, r9, r10, r11, r12
    band_step \shared, r10, r9, r12, r11
#ifdef EQ_PROBE_029
    subs    r1, r1, #2
#else
    sub     r1, r1, #2
    cmp     r1, #2
#endif
    bhs     1b
2:
    tst     r1, #1
    beq     .Lband_done
    band_step \shared, r9, r10, r11, r12
    b       .Lband_done_odd
.endm

    band_loop 0
.Lband_shared:
    band_loop 1
.Lband_done:
    ldr     r2, [sp], #4
    stmia   r2, {r9-r12}
    ldmia   sp!, {r4-r11, lr}
    bx      lr
.Lband_done_odd:
    ldr     r2, [sp], #4
    str     r10, [r2]
    str     r9, [r2, #4]
    str     r12, [r2, #8]
    str     r11, [r2, #12]
    ldmia   sp!, {r4-r11, lr}
    bx      lr

/* floor((numerator << 29) / denominator), with numerator < denominator
   <= 2^30. Start with the integer remainder and emit one fractional bit
   per step. The doubled remainder fits a word. */
.macro fraction_bit
    mov     r0, r0, lsl #1
    cmp     r0, r1
    subhs   r0, r0, r1
    adc     r3, r3, r3
.endm
.global eq_dsp_fraction
eq_dsp_fraction:
    mov     r3, #0
    mov     r2, #7
    fraction_bit
.Lfraction:
    .rept 4
    fraction_bit
    .endr
    subs    r2, r2, #1
    bne     .Lfraction
    mov     r0, r3
    bx      lr

/* Private probe copy. Both addresses are word-aligned and bytes is 8192. */
.global eq_probe_copy_a32
eq_probe_copy_a32:
    stmdb   sp!, {r4-r10, lr}
.Lcopy:
    ldmia   r1!, {r3-r10}
    stmia   r0!, {r3-r10}
    subs    r2, r2, #32
    bne     .Lcopy
    ldmia   sp!, {r4-r10, lr}
    bx      lr

/* 16,384 register-only iterations as an effective clock/fetch witness. */
.p2align 4
.global eq_probe_core_loop_a32
eq_probe_core_loop_a32:
    mov     r0, #16384
.Lcore:
    subs    r0, r0, #1
    bne     .Lcore
    bx      lr

#ifdef EQ_PROBE_029
/* PCM16 and the preamp's exact original rounding feed band 1 directly.
   Its output goes to the Q14 tile. The first filters use the general MAC. */
.macro first_step x1, x2, y1, y2
    smull   r2, r3, r6, \x2
    smlal   r2, r3, r8, \y2
    ldrsh   \x2, [r0], #4
    smull   \x2, \y2, lr, \x2
    movs    \x2, \x2, lsr #15
    adc     \x2, \x2, \y2, lsl #17
    smlal   r2, r3, r4, \x2
    smlal   r2, r3, r5, \x1
    smlal   r2, r3, r7, \y1
    narrow  r2, r3, \y2
    str     \y2, [r1], #8
.endm

.global eq_dsp_first_band_a32
eq_dsp_first_band_a32:
    stmdb   sp!, {r3-r11, lr}
    ldr     lr, [sp, #44]             @ preamp
    ldr     r4, [sp, #40]             @ coefficients
    add     r2, r0, r2, lsl #2
    sub     r2, r2, #4               @ address of the last PCM sample
    stmdb   sp!, {r2}
    ldmia   r3, {r9-r12}
    ldmia   r4, {r4-r8}
    b       .Lfirst_pair_check
    .p2align 5
.Lfirst_pair:
    first_step r9, r10, r11, r12
    first_step r10, r9, r12, r11
.Lfirst_pair_check:
    ldr     r2, [sp]
    cmp     r0, r2
    blo     .Lfirst_pair
    beq     .Lfirst_odd
    ldr     r2, [sp, #4]
    stmia   r2, {r9-r12}
    b       .Lfirst_done
.Lfirst_odd:
    first_step r9, r10, r11, r12
    ldr     r2, [sp, #4]
    str     r10, [r2]
    str     r9, [r2, #4]
    str     r12, [r2, #8]
    str     r11, [r2, #12]
.Lfirst_done:
    add     sp, sp, #8
    ldmia   sp!, {r4-r11, lr}
    bx      lr

/* (Q14 channel, channel state snapshot, coefficients, low-output channel).
   The loop keeps low, high and previous in registers. Each channel stores
   low into the opposite mix channel and high back into its original tile. */
.global eq_dsp_crossfeed_filter_a32
eq_dsp_crossfeed_filter_a32:
    stmdb   sp!, {r1, r4-r11, lr}
    mov     lr, r3
    ldmia   r1, {r8-r11}              @ low, high, previous, frames
    ldmia   r2, {r4-r6}               @ low_in, low_pole, high_in
    ldr     r7, [r2, #16]
    b       .Lcrossfeed_filter
    .p2align 5
.Lcrossfeed_filter:
    ldr     r12, [r0]
    smull   r2, r3, r5, r8
    smlal   r2, r3, r4, r12
    /* Positive coefficients sum to less than unity at both rates. */
    round_q29 r2, r3, r8
    str     r8, [lr], #8
    subs    r1, r9, r10
    smull   r2, r3, r6, r12
    smlal   r2, r3, r7, r1
    addvs   r3, r3, r7
    narrow  r2, r3, r9
    str     r9, [r0], #8
    mov     r10, r12
    subs    r11, r11, #1
    bne     .Lcrossfeed_filter
    ldr     r1, [sp], #4
    stmia   r1, {r8-r10}
    ldmia   sp!, {r4-r11, lr}
    bx      lr

/* (interleaved high/output, interleaved opposite low, samples, gain).
   The gain is in [0,1], so the mix may need Q14 saturation. */
.global eq_dsp_crossfeed_mix_a32
eq_dsp_crossfeed_mix_a32:
    stmdb   sp!, {r4-r6, lr}
.Lcrossfeed_mix:
    ldr     r4, [r0]
    ldr     r5, [r1], #4
    adds    r4, r4, r5
    smull   r5, r6, r3, r4
    addvs   r6, r6, r3               @ only +2^31 can overflow
    narrow  r5, r6, r4
    str     r4, [r0], #4
    subs    r2, r2, #1
    bne     .Lcrossfeed_mix
    ldmia   sp!, {r4-r6, lr}
    bx      lr

/* Same zero-wait cycle count as the compact witness. The loop body spans
   120 bytes, changing fetch behavior while keeping all data in registers. */
.p2align 5
.global eq_probe_fetch_loop_a32
eq_probe_fetch_loop_a32:
    mov     r0, #2048
.Lfetch:
    .rept 28
    mov     r0, r0
    .endr
    subs    r0, r0, #1
    bne     .Lfetch
    bx      lr

/* Repeated 512-byte private working tile with one load/store per sample,
   as in a band sweep. Under zero-wait timing the body costs 64,798 cycles. */
.p2align 5
.global eq_probe_tile_loop_a32
eq_probe_tile_loop_a32:
    mov     r1, #72
.Ltile_pass:
    mov     r2, r0
    mov     r3, #64
.Ltile_word:
    ldr     r12, [r2]
    str     r12, [r2], #8
    ldr     r12, [r2, #-4]
    str     r12, [r2, #-4]
    subs    r3, r3, #1
    bne     .Ltile_word
    subs    r1, r1, #1
    bne     .Ltile_pass
    bx      lr

/* (dry PCM16, rendered tile, block scratch, sample count with Q14 flag,
    level totals). Keep both wide accumulators and both peaks in registers. */
.macro level_scan round
1:
    ldrsh   r10, [r0], #2
    ldr     r11, [r1], #4
    .if \round
    add     r11, r11, #8192
    mov     r11, r11, asr #14
    .endif
    str     r11, [r2], #4
    smlal   r4, r5, r10, r10
    smlal   r6, r7, r11, r11
    cmp     r10, #0
    rsbmi   r10, r10, #0
    cmp     r11, #0
    rsbmi   r11, r11, #0
    cmp     r10, r8
    movhi   r8, r10
    cmp     r11, r9
    movhi   r9, r11
    subs    r3, r3, #1
    bne     1b
.endm

.global eq_stream_levels_a32
eq_stream_levels_a32:
    stmdb   sp!, {r4-r11, lr}
    ldr     lr, [sp, #36]
    ldmia   lr, {r4-r9}
    cmp     r3, #0
    bmi     .Llevels_q14
    level_scan 0
    b       .Llevels_done
.Llevels_q14:
    bic     r3, r3, #0x80000000
    level_scan 1
.Llevels_done:
    stmia   lr, {r4-r9}
    ldmia   sp!, {r4-r11, lr}
    bx      lr

/* The peak bound guarantees abs(sample * gain) <= 32768 * 32768.
   Correct negative products before shifting to truncate toward zero. */
.macro scale_sample sample, unity
    .if !\unity
    muls    r12, r3, \sample
    addmi   r12, r12, r5
    mov     \sample, r12, asr #15
    .endif
    cmp     \sample, r5
    movgt   \sample, r5
.endm

.macro scale_frame unity
    ldmia   r0!, {r6-r7}
    scale_sample r6, \unity
    scale_sample r7, \unity
    strh    r6, [r1], #2
    strh    r7, [r1], #2
.endm

.global eq_stream_scale_a32
eq_stream_scale_a32:
    stmdb   sp!, {r4-r7, lr}
    ldr     r4, [sp, #20]
    mov     r5, #32768
    sub     r5, r5, #1
    cmp     r3, r4
    beq     .Lscale_fixed
.Lscale_ramp:
    scale_frame 0
    add     r3, r3, #16
    cmp     r3, r4
    movhi   r3, r4
    subs    r2, r2, #1
    beq     .Lscale_done
    cmp     r3, r4
    blo     .Lscale_ramp
.Lscale_fixed:
    cmp     r3, #32768
    beq     .Lscale_unity
.Lscale_attenuated:
    scale_frame 0
    subs    r2, r2, #1
    bne     .Lscale_attenuated
    b       .Lscale_done
.Lscale_unity:
    scale_frame 1
    subs    r2, r2, #1
    bne     .Lscale_unity
.Lscale_done:
    mov     r0, r3
    ldmia   sp!, {r4-r7, lr}
    bx      lr

/* (Q14 stereo, frames through next RMS boundary, gain/step/power, limiter).
   Run the peak check and detector without touching per-frame DSP state. */
.macro span_gain sample, gain
    smull   r0, r1, \gain, \sample
    round_q29 r0, r1, \sample
.endm

.global eq_dsp_level_span_a32
eq_dsp_level_span_a32:
    stmdb   sp!, {r2-r11, lr}
    mov     r4, r0
    mov     r5, r1
    ldmia   r2, {r6-r9}
    ldr     r10, =(EQ_LEVEL_PEAK << 14)
    b       .Llevel_span
    .p2align 5
.Llevel_span:
    ldmia   r4, {r11-r12}
    mov     r0, r11, asr #15
    mov     r1, r12, asr #15
    mul     r2, r0, r0
    mla     r3, r1, r1, r2
    adds    r8, r8, r3
    adc     r9, r9, #0
    add     r6, r6, r7
    span_gain r11, r6
    span_gain r12, r6
    /* Bias both samples by the ceiling and range-check as unsigned. */
    add     r0, r11, r10
    add     r1, r12, r10
    cmp     r0, r10, lsl #1
    cmpls   r1, r10, lsl #1
    bhi     .Llevel_limit
.Llevel_store:
    stmia   r4!, {r11-r12}
    subs    r5, r5, #1
    bne     .Llevel_span
    ldr     r2, [sp], #8
    stmia   r2, {r6-r9}
    ldmia   sp!, {r4-r11, lr}
    bx      lr

.Llevel_limit:
    cmp     r11, #0
    rsbmi   r0, r11, #0
    movpl   r0, r11
    cmp     r12, #0
    rsbmi   r1, r12, #0
    movpl   r1, r12
    cmp     r0, r1
    movlo   r0, r1
    ldr     r3, [sp, #4]
    str     r12, [sp, #-4]!          @ align stack at the C call
    mov     lr, pc
    bx      r3
    ldr     r12, [sp], #4
    mov     r2, r0
    span_gain r11, r2
    span_gain r12, r2
    b       .Llevel_store
.ltorg
#endif
