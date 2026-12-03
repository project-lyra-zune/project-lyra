.syntax unified
.arch armv4t
.text
.arm
.p2align 2
.global eq_live_copy
.type eq_live_copy, %function
eq_live_copy:
    push    {r4-r10, lr}
    mov     r2, #256
1:
    ldmia   r1!, {r3-r10}
    stmia   r0!, {r3-r10}
    subs    r2, r2, #1
    bne     1b
    ldr     r3, [r0, #-4]       @ Read back the last store before publishing.
    pop     {r4-r10, lr}
    bx      lr
.size eq_live_copy, .-eq_live_copy
