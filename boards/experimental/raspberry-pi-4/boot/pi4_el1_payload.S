/* SPDX-License-Identifier: MIT */
/* Carries the EL1 test, linked for 0x40000000, inside the EL2 stub's image; pi4_el2.c copies it there.
 * EL1_BIN is the test's flat image, from build_pi4_el2.py. */
.section .rodata
.balign 16
.global el1_payload_start
el1_payload_start:
.incbin EL1_BIN
.global el1_payload_end
el1_payload_end:
