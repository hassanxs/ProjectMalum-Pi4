/* SPDX-License-Identifier: MIT */
/* The EL1 test, run at 0x40000000 where Apple's kernel will be (pi4_el2.c copies it there). Its 16 KiB page tables
 * and test pages follow it; the identity map it builds covers 0x40000000..0x42000000. */
ENTRY(el1_test_entry)
SECTIONS
{
  . = 0x40000000;
  .text : { KEEP(*(.text.entry)) *(.text*) }
  .rodata : ALIGN(16) { *(.rodata*) }
  .data : ALIGN(16) { *(.data*) }
  .bss (NOLOAD) : ALIGN(16) { __el1_bss_start = .; *(.bss*) *(COMMON) . = ALIGN(16); __el1_bss_end = .; }
  . = ALIGN(16);
  . += 0x4000;
  el1_stack_top = .;
  /DISCARD/ : { *(.comment*) *(.eh_frame*) *(.note*) }
}
