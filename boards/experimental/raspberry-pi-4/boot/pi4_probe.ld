/* SPDX-License-Identifier: MIT */
/* The Raspberry Pi 4 EL2 probe, loaded by the firmware at 0x80000 (kernel_address in tryboot.txt). */
ENTRY(_start)
SECTIONS {
    . = 0x80000;
    .text : { KEEP(*(.text.start)) *(.text*) }
    .rodata : ALIGN(16) { *(.rodata*) }
    .data : ALIGN(16) { *(.data*) }
    .bss (NOLOAD) : ALIGN(16) { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(16); __bss_end = .; }
    . = ALIGN(16);
    . += 0x4000;
    stack_top = .;
    /DISCARD/ : { *(.comment*) *(.eh_frame*) *(.note*) }
}
