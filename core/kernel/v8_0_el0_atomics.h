/* SPDX-License-Identifier: MIT */
/* See v8_0_el0_atomics.c. Same contracts as v8_lse_cas_split, v8_lse_rmw_split and v8_lse_casp_split. */
#ifndef MALUM_V8_0_EL0_ATOMICS_H
#define MALUM_V8_0_EL0_ATOMICS_H
#include <stdint.h>

uint64_t v8_el0_cas(volatile void *p0, volatile void *p1, uint32_t len0, uint32_t bytes, uint64_t cmp_v,
                    uint64_t new_v);
uint64_t v8_el0_rmw(volatile void *p0, volatile void *p1, uint32_t len0, uint32_t bytes, uint32_t opc, uint64_t op_v);
void v8_el0_casp(volatile void *p0, volatile void *p1, uint32_t len0, uint32_t reg_bytes, uint64_t cmp0, uint64_t cmp1,
                 uint64_t new0, uint64_t new1, uint64_t *old0, uint64_t *old1);
#endif
