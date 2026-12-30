// SPDX-License-Identifier: MIT
// First code of the Raspberry Pi 4 EL2 probe. The firmware loads the image at 0x80000 and enters it on CPU 0 at
// EL2 with x0 = the address of its device tree; the other three cores wait in the firmware's spin table and never
// come here. QEMU's raspi4b starts the same way.
    .section .text.start, "ax"
    .global _start
_start:
    mov     x19, x0                 // device tree from the firmware
    mrs     x1, mpidr_el1
    and     x1, x1, #0xff
    cbnz    x1, park
    ldr     x1, =stack_top
    mov     sp, x1
    ldr     x1, =__bss_start
    ldr     x2, =__bss_end
1:  cmp     x1, x2
    b.hs    2f
    str     xzr, [x1], #8
    b       1b
2:  mov     x0, x19
    bl      probe_main
park:
    wfe
    b       park

// One table for whatever EL we run at. A synchronous exception records ESR/FAR/ELR and stops, so a bad access
// in the probe says where it was instead of hanging silently.
    .balign 2048
    .global probe_vectors
probe_vectors:
    .rept 4
    .balign 128
    b       on_exception
    .endr
    .rept 4
    .balign 128
    b       on_exception
    .endr
    .rept 8
    .balign 128
    b       on_exception
    .endr

on_exception:
    mrs     x9, CurrentEL
    lsr     x9, x9, #2
    cmp     x9, #2
    b.ne    3f
    mrs     x0, esr_el2
    mrs     x1, far_el2
    mrs     x2, elr_el2
    b       4f
3:  mrs     x0, esr_el1
    mrs     x1, far_el1
    mrs     x2, elr_el1
4:  bl      probe_exception
5:  wfe
    b       5b
