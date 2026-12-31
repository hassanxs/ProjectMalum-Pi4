/* SPDX-License-Identifier: MIT */
/* The LSE atomics of v8_0_lse_common.h out of line, for malum_el1_shim.c's ARMv8.0 user-space emulation
 * (MALUM_V8_0_EL0). The shim's region is full, so they live in the slot of v8_0_simd.c (inject_el1_shim.py,
 * V8_0_SIMD_VA) and the shim calls them there. */
#include "v8_0_el0_atomics.h"
#include "v8_0_lse_common.h"

uint64_t v8_el0_cas(volatile void *p0, volatile void *p1, uint32_t len0, uint32_t bytes, uint64_t cmp_v,
                    uint64_t new_v) {
    return v8_lse_cas_split(p0, p1, len0, bytes, cmp_v, new_v);
}

uint64_t v8_el0_rmw(volatile void *p0, volatile void *p1, uint32_t len0, uint32_t bytes, uint32_t opc, uint64_t op_v) {
    return v8_lse_rmw_split(p0, p1, len0, bytes, opc, op_v);
}

void v8_el0_casp(volatile void *p0, volatile void *p1, uint32_t len0, uint32_t reg_bytes, uint64_t cmp0, uint64_t cmp1,
                 uint64_t new0, uint64_t new1, uint64_t *old0, uint64_t *old1) {
    v8_lse_casp_split(p0, p1, len0, reg_bytes, cmp0, cmp1, new0, new1, old0, old1);
}
