/* SPDX-License-Identifier: MIT */
ENTRY(_start)
SECTIONS {
    . = 0x80000;
    .text : { KEEP(*(.text.start)) *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    .bss (NOLOAD) : { . = ALIGN(16384); *(.bss*) *(COMMON) }
    . = ALIGN(16);
    . += 0x10000;
    stack_top = .;
}
