// SPDX-License-Identifier: MIT
// Entry and exception vectors for the QEMU raspi4b Cortex-A72 check. QEMU loads the raw image at 0x80000;
// only CPU 0 gets here. The synchronous handler records ESR and skips the faulting instruction, so the C code can
// try an instruction and see whether it trapped.
    .section .text.start, "ax"
    .global _start
_start:
    mrs     x0, mpidr_el1
    and     x0, x0, #3
    cbnz    x0, park
    ldr     x0, =stack_top
    mov     sp, x0
    bl      main
park:
    wfe
    b       park

// One table serves EL1, EL2 and EL3: main() writes it to the VBAR of the EL it runs at.
    .balign 2048
    .global vectors
vectors:
    .rept 4             // current EL with SP0: sync, irq, fiq, serror
    .balign 128
    b       unexpected
    .endr
    .balign 128         // current EL with SPx: sync
    b       sync_handler
    .rept 15
    .balign 128
    b       unexpected
    .endr

sync_handler:
    mrs     x9, CurrentEL
    lsr     x9, x9, #2
    cmp     x9, #3
    b.eq    1f
    cmp     x9, #2
    b.eq    2f
    mrs     x10, esr_el1
    mrs     x11, elr_el1
    add     x11, x11, #4
    msr     elr_el1, x11
    b       3f
1:  mrs     x10, esr_el3
    mrs     x11, elr_el3
    add     x11, x11, #4
    msr     elr_el3, x11
    b       3f
2:  mrs     x10, esr_el2
    mrs     x11, elr_el2
    add     x11, x11, #4
    msr     elr_el2, x11
3:  ldr     x12, =trap_esr
    str     x10, [x12]
    ldr     x12, =trap_count
    ldr     x13, [x12]
    add     x13, x13, #1
    str     x13, [x12]
    eret

unexpected:
    ldr     x0, =msg_unexpected
    bl      uart_puts
4:  wfe
    b       4b

    .section .rodata
msg_unexpected:
    .asciz "UNEXPECTED EXCEPTION\n"
