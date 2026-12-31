/* SPDX-License-Identifier: MIT */
/* FEAT_DotProd, FEAT_RDM and FEAT_FP16 for a CPU that has none of them. From Pumila's Pi 3 port
 * (github.com/msfbeast/pumila, malum-xlate/pi3/simd_ext.h at 065b68e, MIT).
 *
 * Every Apple chip has all three and macOS uses them without asking; ARMv8.0 cores such as the Pi 3's Cortex-A53 and the Pi 4's Cortex-A72 stop on them with an
 * undefined instruction. simd_ext.c emulates them on saved registers. */
#ifndef MALUM_V8_0_SIMD_H
#define MALUM_V8_0_SIMD_H

#include <stdint.h>

struct v8_simd_regs {
    uint64_t *x;       /* x0 to x30 */
    uint64_t (*v)[2];  /* v0 to v31, bits 63:0 first */
    uint32_t *nzcv;    /* in bits 31:28, the others stay */
    uint32_t *fpsr;
    uint32_t fpcr;
};

/* Execute w. Returns 0, with no register changed, if it is not one of these instructions. */
int v8_simd_exec(uint32_t w, const struct v8_simd_regs *r);

#ifdef MALUM_V8_0_SIMD_EL0 /* needs el0_translate.h */
/* Emulate code[0] for user space and go on through the ones after it, up to `words`, so that a run of them costs one
 * trap. Same contract as sha512_run_emulate(). */
static inline int v8_simd_run_emulate(arm_saved_state64_t *ss, const volatile uint32_t *code, uint32_t words) {
    if (!neon_state_ok(ss)) return SHIM_UNHANDLED;
    const struct v8_simd_regs r = {
        .x = (uint64_t *)((uint8_t *)ss + 8), /* x0; fp and lr follow x28 */
        .v = (uint64_t (*)[2])((uint8_t *)ss + CTX_NEON_Q_OFF),
        .nzcv = (uint32_t *)((uint8_t *)ss + __builtin_offsetof(arm_saved_state64_t, cpsr)),
        .fpsr = (uint32_t *)((uint8_t *)ss + CTX_FPSR_OFF),
        .fpcr = *(const uint32_t *)((const uint8_t *)ss + CTX_FPCR_OFF),
    };
    uint32_t i = 0;
    while (i < words && v8_simd_exec(code[i], &r)) ++i;
    ss->pc += 4ULL * i;
    return i != 0u ? SHIM_HANDLED : SHIM_UNHANDLED;
}
#endif

#endif
