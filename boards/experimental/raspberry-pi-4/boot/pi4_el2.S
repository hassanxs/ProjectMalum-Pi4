/* SPDX-License-Identifier: MIT */
/* EL2 stub for the Raspberry Pi 4 (BCM2711, Cortex-A72): entry, exception vectors and the drop to EL1. The shape
 * follows boards/raspberry-pi-5/boot/malum_el2.S. The firmware enters CPU 0 at EL2 at 0x80000 with the device tree's
 * address in x0; the other cores wait in the firmware's spin table. */
.section .text.boot, "ax"
.global _start
_start:
    mov  x20, x0                    /* device tree from the firmware */
    mrs  x10, mpidr_el1
    and  x10, x10, #0xff

    /* Per-CPU 16 KiB EL2 stacks below the image: cpu0 0x80000, cpu1 0x7c000, cpu2 0x78000, cpu3 0x74000.
     * The firmware's spin table and its own stub end below 0x1000. */
    ldr  x0, =0x80000
    lsl  x1, x10, #14
    sub  sp, x0, x1

    adr  x0, el2_vectors
    msr  vbar_el2, x0
    isb

    cbz  x10, 1f
    mov  x0, x10
    bl   el2_secondary_main
0:  wfe
    b    0b

1:  adrp x0, __bss_start
    add  x0, x0, :lo12:__bss_start
    adrp x1, __bss_end
    add  x1, x1, :lo12:__bss_end
2:  cmp  x0, x1
    b.hs 3f
    stp  xzr, xzr, [x0], #16
    b    2b
3:  mov  x0, x20
    bl   el2_main
4:  wfe
    b    4b

/* TrapFrame in pi4_el2.c: x0..x30, elr, spsr. */
.macro SAVE_REGS
    sub  sp, sp, #272
    stp  x0,  x1,  [sp, #0]
    stp  x2,  x3,  [sp, #16]
    stp  x4,  x5,  [sp, #32]
    stp  x6,  x7,  [sp, #48]
    stp  x8,  x9,  [sp, #64]
    stp  x10, x11, [sp, #80]
    stp  x12, x13, [sp, #96]
    stp  x14, x15, [sp, #112]
    stp  x16, x17, [sp, #128]
    stp  x18, x19, [sp, #144]
    stp  x20, x21, [sp, #160]
    stp  x22, x23, [sp, #176]
    stp  x24, x25, [sp, #192]
    stp  x26, x27, [sp, #208]
    stp  x28, x29, [sp, #224]
    mrs  x0, elr_el2
    mrs  x1, spsr_el2
    stp  x30, x0,  [sp, #240]
    str  x1,       [sp, #256]
.endm

.macro RESTORE_REGS
    ldr  x1,       [sp, #256]
    ldp  x30, x0,  [sp, #240]
    msr  spsr_el2, x1
    msr  elr_el2,  x0
    ldp  x28, x29, [sp, #224]
    ldp  x26, x27, [sp, #208]
    ldp  x24, x25, [sp, #192]
    ldp  x22, x23, [sp, #176]
    ldp  x20, x21, [sp, #160]
    ldp  x18, x19, [sp, #144]
    ldp  x16, x17, [sp, #128]
    ldp  x14, x15, [sp, #112]
    ldp  x12, x13, [sp, #96]
    ldp  x10, x11, [sp, #80]
    ldp  x8,  x9,  [sp, #64]
    ldp  x6,  x7,  [sp, #48]
    ldp  x4,  x5,  [sp, #32]
    ldp  x2,  x3,  [sp, #16]
    ldp  x0,  x1,  [sp, #0]
    add  sp, sp, #272
    eret
.endm

/* Every slot is one branch. Exceptions taken at EL2 itself are bugs of ours: they print and stop. */
.balign 2048
.global el2_vectors
el2_vectors:
    .balign 128
    b    el2_unhandled          /* current EL, SP0: sync */
    .balign 128
    b    el2_unhandled          /* irq */
    .balign 128
    b    el2_unhandled          /* fiq */
    .balign 128
    b    el2_unhandled          /* serror */
    .balign 128
    b    el2_unhandled          /* current EL, SPx: sync */
    .balign 128
    b    el2_unhandled          /* irq */
    .balign 128
    b    el2_unhandled          /* fiq */
    .balign 128
    b    el2_unhandled          /* serror */
    .balign 128
    b    el2_sync_a64           /* lower EL, AArch64: sync */
    .balign 128
    b    el2_irq_a64            /* irq */
    .balign 128
    b    el2_unhandled          /* fiq */
    .balign 128
    b    el2_unhandled          /* serror */
    .balign 128
    b    el2_unhandled          /* lower EL, AArch32: sync */
    .balign 128
    b    el2_unhandled
    .balign 128
    b    el2_unhandled
    .balign 128
    b    el2_unhandled

el2_sync_a64:
    SAVE_REGS
    mov  x0, sp
    bl   el2_handle_sync
    bl   el2_sync_exit
    RESTORE_REGS

el2_irq_a64:
    SAVE_REGS
    mov  x0, sp
    bl   el2_handle_irq
    RESTORE_REGS

el2_unhandled:
    SAVE_REGS
    mov  x0, sp
    bl   el2_handle_unhandled
5:  wfe
    b    5b

/* enter_el1(entry, x0 for the entry): EL1h with DAIF masked, MMU off. Does not return. The core's EL2 stack starts
 * empty again (as _start sets it), as a core turned off by PSCI comes here from inside a trap. */
.global enter_el1
enter_el1:
    mrs  x9, mpidr_el1
    and  x9, x9, #0xff
    ldr  x10, =0x80000
    sub  x10, x10, x9, lsl #14
    mov  sp, x10
    msr  elr_el2, x0
    mov  x0, #0x3c5
    msr  spsr_el2, x0
    mov  x0, x1
    mov  x1, xzr
    mov  x2, xzr
    mov  x3, xzr
    isb
    eret
