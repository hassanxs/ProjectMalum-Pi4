// SPDX-License-Identifier: MIT
// EL1 entry for emulating the kernel's LSE atomics and cryptography instructions on ARMv8.0 cores (Cortex-A72,
// Cortex-A53), which have neither: installed ahead of XNU's VBAR_EL1+0x000 (el1_sp0_sync) and +0x200
// (el1_sp1_sync). An undefined-instruction trap (EC 0) that v8_0_lse_el1.c emulates returns straight to the
// instruction after it; everything else goes on to XNU with every register and NZCV as they were.
// From Pumila's Pi 3 port (github.com/msfbeast/pumila, malum-xlate/pi3/lse_el1.S at 065b68e, MIT). Change: the
// hand-off to XNU no longer goes through x16 (Pumila's lost the interrupted code's x16 there); each vector has its
// own exit with a direct branch.
// ESR_EL1 is not put back: the outer value is gone before this code starts (the kernel's fleh_synchronous reads
// the saved copy instead, see inject_el1_shim.py), and EL2 traps writes to it (HCR_EL2.TVM).
// Preserves x18 (XNU platform register).
.text
.balign 4

.macro SAVE_REST
    stp     x2,  x3,  [sp, #16]
    stp     x4,  x5,  [sp, #32]
    stp     x6,  x7,  [sp, #48]
    stp     x8,  x9,  [sp, #64]
    stp     x10, x11, [sp, #80]
    stp     x12, x13, [sp, #96]
    stp     x14, x15, [sp, #112]
    stp     x16, x17, [sp, #128]
    stp     x18, x19, [sp, #144]
    stp     x20, x21, [sp, #160]
    stp     x22, x23, [sp, #176]
    stp     x24, x25, [sp, #192]
    stp     x26, x27, [sp, #208]
    stp     x28, x29, [sp, #224]
    mrs     x1, elr_el1
    mrs     x2, spsr_el1
    stp     x30, x1,  [sp, #240]
    str     x2,       [sp, #256]
.endm

.macro RESTORE_ALL
    ldr     x2,       [sp, #256]
    ldp     x30, x1,  [sp, #240]
    msr     spsr_el1, x2
    msr     elr_el1,  x1
    ldp     x28, x29, [sp, #224]
    ldp     x26, x27, [sp, #208]
    ldp     x24, x25, [sp, #192]
    ldp     x22, x23, [sp, #176]
    ldp     x20, x21, [sp, #160]
    ldp     x18, x19, [sp, #144]
    ldp     x16, x17, [sp, #128]
    ldp     x14, x15, [sp, #112]
    ldp     x12, x13, [sp, #96]
    ldp     x10, x11, [sp, #80]
    ldp     x8,  x9,  [sp, #64]
    ldp     x6,  x7,  [sp, #48]
    ldp     x4,  x5,  [sp, #32]
    ldp     x2,  x3,  [sp, #16]
    ldp     x0,  x1,  [sp, #0]
    add     sp, sp, #288
.endm

// One entry per vector. Frame: x0..x30, ELR, SPSR and a spare word (LseFrame in v8_0_lse_el1.c), 288 bytes.
.macro ENTRY name, xnu
.global \name
\name:
    stp     x0, x1, [sp, #-16]!
    mrs     x0, esr_el1
    lsr     w0, w0, #26
    cbnz    w0, 1f                  // not EC 0: XNU's at once
    ldp     x0, x1, [sp], #16
    sub     sp, sp, #288
    stp     x0, x1, [sp, #0]
    SAVE_REST
    mov     x0, sp
    bl      malum_el1_lse_emulate
    cbz     w0, 2f
    RESTORE_ALL                     // emulated: ELR is already past it
    eret
2:  RESTORE_ALL                     // not ours: XNU sees the trap as it came
    b       \xnu
1:  ldp     x0, x1, [sp], #16
    b       \xnu
.endm

ENTRY malum_lse_el1_sp0_entry, xnu_el1_sp0_sync
ENTRY malum_lse_el1_sp1_entry, xnu_el1_sp1_sync
