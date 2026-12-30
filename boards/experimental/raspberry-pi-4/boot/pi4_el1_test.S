/* SPDX-License-Identifier: MIT */
/* Entry and exception vectors of the EL1 test that the Raspberry Pi 4's EL2 stub starts until Apple's kernel can run. */
.section .text, "ax"
.global el1_test_entry
el1_test_entry:
    ldr  x1, =el1_stack_top
    mov  sp, x1
    adr  x1, el1_vectors
    msr  vbar_el1, x1
    isb
    bl   el1_test_main
0:  wfe
    b    0b

.macro SAVE_CALLER
    sub  sp, sp, #192
    stp  x0,  x1,  [sp, #0]
    stp  x2,  x3,  [sp, #16]
    stp  x4,  x5,  [sp, #32]
    stp  x6,  x7,  [sp, #48]
    stp  x8,  x9,  [sp, #64]
    stp  x10, x11, [sp, #80]
    stp  x12, x13, [sp, #96]
    stp  x14, x15, [sp, #112]
    stp  x16, x17, [sp, #128]
    stp  x18, x29, [sp, #144]
    mrs  x0, elr_el1
    mrs  x1, spsr_el1
    stp  x30, x0,  [sp, #160]
    str  x1,       [sp, #176]
.endm

.macro RESTORE_CALLER
    ldr  x1,       [sp, #176]
    ldp  x30, x0,  [sp, #160]
    msr  spsr_el1, x1
    msr  elr_el1,  x0
    ldp  x18, x29, [sp, #144]
    ldp  x16, x17, [sp, #128]
    ldp  x14, x15, [sp, #112]
    ldp  x12, x13, [sp, #96]
    ldp  x10, x11, [sp, #80]
    ldp  x8,  x9,  [sp, #64]
    ldp  x6,  x7,  [sp, #48]
    ldp  x4,  x5,  [sp, #32]
    ldp  x2,  x3,  [sp, #16]
    ldp  x0,  x1,  [sp, #0]
    add  sp, sp, #192
    eret
.endm

/* Only an IRQ at EL1 with SP_EL1 is expected; everything else reports itself and stops. */
.balign 2048
el1_vectors:
    .balign 128
    b    el1_bad
    .balign 128
    b    el1_bad
    .balign 128
    b    el1_bad
    .balign 128
    b    el1_bad
    .balign 128
    b    el1_bad                /* current EL, SPx: sync */
    .balign 128
    b    el1_irq                /* irq */
    .balign 128
    b    el1_bad
    .balign 128
    b    el1_bad
    .rept 8
    .balign 128
    b    el1_bad
    .endr

el1_irq:
    SAVE_CALLER
    bl   el1_test_irq
    RESTORE_CALLER

el1_bad:
    mrs  x0, esr_el1
    mrs  x1, elr_el1
    mrs  x2, far_el1
    bl   el1_test_bad
1:  wfe
    b    1b
