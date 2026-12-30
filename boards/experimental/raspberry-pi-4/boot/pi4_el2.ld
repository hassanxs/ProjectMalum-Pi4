/* SPDX-License-Identifier: MIT */
/* The Raspberry Pi 4's EL2 stub, loaded by the firmware at 0x80000 (kernel_address in tryboot.txt). RX and RW in
 * separate segments, as boards/raspberry-pi-5/boot/malum_el2.ld. The EL2 stacks are below 0x80000 (pi4_el2.S). */
ENTRY(_start)

PHDRS
{
  text PT_LOAD FLAGS(5);
  data PT_LOAD FLAGS(6);
}

SECTIONS
{
  . = 0x80000;
  .text : { *(.text.boot) *(.text*) } :text
  .rodata : ALIGN(16) { *(.rodata*) } :text
  . = ALIGN(64);
  .data : { *(.data*) } :data
  .bss (NOLOAD) : ALIGN(16) {
    __bss_start = .;
    *(.bss*)
    *(COMMON)
    . = ALIGN(16);
    __bss_end = .;
  } :data
  . = ALIGN(16);
  . += 0x4000;
  el1_stack_top = .;   /* the EL1 test's stack */
  /DISCARD/ : { *(.comment*) *(.eh_frame*) *(.note*) *(.ARM.attributes*) }
}
