.syntax unified
.arch armv4t
.text
.p2align 2
.thumb
.thumb_func
.global eq_probe_entry
eq_probe_entry:
    bx      pc
    nop
.arm
    cmp     r0, #0
    movne   r0, #0
    bxne    lr
    push    {r4, lr}
    mov     r4, sp
    adr     r3, .Lstack_delta
    ldr     r12, [r3]
    add     sp, r3, r12
    bic     sp, sp, #7
.global eq_probe_worker_branch
eq_probe_worker_branch:
    .inst   0xfeedface
    mov     sp, r4
    pop     {r4, lr}
    bx      lr
.global eq_probe_stack_delta
eq_probe_stack_delta:
.Lstack_delta:
    .word   0xfeedface
