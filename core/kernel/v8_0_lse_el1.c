/* SPDX-License-Identifier: MIT */
/* Pure ARMv8.0-A emulator for the LSE atomics and cryptography instructions that trap from EL1 on ARMv8.0 cores
 * (Cortex-A72, Cortex-A53). From Pumila's Pi 3 port (github.com/msfbeast/pumila, malum-xlate/pi3/lse_el1.c at
 * 065b68e, MIT). Unaligned atomics and ones on a page table that EL2 write-protects go to EL2 (HVC 0x77770010). */
#include "v8_0_crypto.h"
#include "v8_0_lse_common.h"

void v8_vreg_read(uint32_t r, uint64_t out[2]);
void v8_vreg_write(uint32_t r, const uint64_t in[2]);

/* Cryptography instructions come in runs. Going on to the next one saves its trap; interrupts are masked here,
 * so not for too long. */
#define CRYPTO_RUN_MAX 16u

typedef struct {
    uint64_t x[31];
    uint64_t elr;
    uint64_t spsr;
    uint64_t fallback;
} LseFrame;

static inline uint64_t lse_read_reg(const LseFrame *f, uint32_t r) {
    return (r < 31u) ? f->x[r] : 0ULL;
}

static inline uint64_t lse_read_sp_reg(const LseFrame *f, uint32_t r) {
    return (r < 31u) ? f->x[r] : ((uint64_t)(uintptr_t)f + 288ULL);
}

static inline void lse_write_reg(LseFrame *f, uint32_t r, uint64_t v) {
    if (r < 31u) f->x[r] = v;
}

static uint64_t el1_va_to_ipa(uint64_t va) {
    uint64_t par = 1;
    __asm__ volatile("at s1e1r, %1\nisb\nmrs %0, par_el1" : "=r"(par) : "r"(va) : "memory");
    if (par & 1ULL) return ~0ULL;
    return (par & 0x0000fffffffff000ULL) | (va & 0xfffULL);
}

static void hvc_lse_el2(uint64_t va, uint64_t meta, uint64_t a0, uint64_t a1,
                        uint64_t a2, uint64_t a3, uint64_t *r0, uint64_t *r1) {
    uint64_t ipa = el1_va_to_ipa(va);
    register uint64_t x0 __asm__("x0") = 0x77770010ULL;
    register uint64_t x1 __asm__("x1") = ipa;
    register uint64_t x2 __asm__("x2") = meta;
    register uint64_t x3 __asm__("x3") = a0;
    register uint64_t x4 __asm__("x4") = a1;
    register uint64_t x5 __asm__("x5") = a2;
    register uint64_t x6 __asm__("x6") = a3;
    __asm__ volatile("hvc #0"
                     : "+r"(x0), "+r"(x1)
                     : "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x6)
                     : "memory");
    *r0 = x0;
    if (r1) *r1 = x1;
}

static int crypto_emulate(LseFrame *f, uint32_t w) {
    uint32_t done = 0;
    while (v8_crypto_match(w)) {
        uint64_t d[2], n[2], m[2];
        v8_vreg_read(w & 31u, d);
        v8_vreg_read((w >> 5) & 31u, n);
        v8_vreg_read((w >> 16) & 31u, m);
        (void)v8_crypto_exec(w, d, n, m);
        v8_vreg_write(w & 31u, d);
        f->elr += 4ULL;
        /* The next page may not be mapped. */
        if (++done == CRYPTO_RUN_MAX || (f->elr & 0xfffULL) == 0ULL) break;
        w = *(const volatile uint32_t *)f->elr;
    }
    return done != 0u;
}

/* The emulation runs at EL1 and doesn't reach EL2, so a hypervisor that watches the guest by its traps can't tell a
 * kernel busy with emulated instructions (the key store's crypto, minutes of it) from a hung one. Now and then, in
 * one 65,536-tick window of the counter out of 1,024, say so: HVC 0x77770022 does nothing else. */
static inline void say_alive(void) {
#ifdef MALUM_V8_0_NO_ALIVE /* tests/test_v8_0_lse.py runs this in a Linux process, where HVC is undefined */
    return;
#endif
    uint64_t now;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(now));
    if (((now >> 16) & 0x3ffu) != 0u) return;
    register uint64_t x0 __asm__("x0") = 0x77770022ULL;
    __asm__ volatile("hvc #0" : "+r"(x0) : : "x1", "x2", "x3", "memory");
}

/* Where the emulated instructions are: when the counter's low 12 bits are 0, tell EL2 the address (HVC 0x77770024),
 * which keeps a histogram for the speed work (what to run inline next, v8_0_lse_inline.py). */
static inline void sample_site(uint64_t pc) {
#ifdef MALUM_V8_0_NO_ALIVE
    (void)pc;
    return;
#endif
    uint64_t now;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(now));
    if ((now & 0xfffu) != 0u) return;
    register uint64_t x0 __asm__("x0") = 0x77770024ULL;
    register uint64_t x1 __asm__("x1") = pc;
    __asm__ volatile("hvc #0" : "+r"(x0) : "r"(x1) : "x2", "x3", "memory");
}

/* True if EL1 can write all n bytes at va now. Kernel memory can be pageable (a buffer mapped into the kernel map,
 * for example EndpointSecurity's): there the real atomic would fault and XNU would page it in, but a fault in here, in
 * the exception handler with interrupts masked, is a nested panic. So such an atomic is declined; it goes on to
 * sleh_synchronous, where malum_el1_shim.c turns it into that data abort, and traps again once the page is in. */
static int el1_writable(uint64_t va, uint32_t n) {
#ifdef MALUM_V8_0_NO_ALIVE /* tests/test_v8_0_lse.py: a Linux process, where AT is undefined and its memory is there */
    (void)va, (void)n;
    return 1;
#endif
    uint64_t par = 1;
    __asm__ volatile("at s1e1w, %1\nisb\nmrs %0, par_el1" : "=r"(par) : "r"(va) : "memory");
    if (par & 1ULL) return 0;
    const uint64_t last = va + n - 1u;
    if ((last ^ va) >> 12) {
        __asm__ volatile("at s1e1w, %1\nisb\nmrs %0, par_el1" : "=r"(par) : "r"(last) : "memory");
        if (par & 1ULL) return 0;
    }
    return 1;
}

int malum_el1_lse_emulate(LseFrame *f) {
    say_alive();
    sample_site(f->elr);
    uint32_t w = *(const volatile uint32_t *)f->elr;
    uint32_t sz = (w >> 30) & 3u;
    uint32_t bytes = 1u << sz;
    uint32_t rs = (w >> 16) & 31u;
    uint32_t rn = (w >> 5) & 31u;
    uint32_t rt = w & 31u;
    uint64_t addr = lse_read_sp_reg(f, rn);

    if ((w & 0xbfa07c00u) == 0x08207c00u) {
        if ((rs & 1u) || (rt & 1u)) return 0;
        uint32_t reg_bytes = sz ? 8u : 4u;
        if (!el1_writable(addr, reg_bytes * 2u)) return 0;
        uint64_t c0 = lse_read_reg(f, rs), c1 = lse_read_reg(f, rs + 1u);
        uint64_t n0 = lse_read_reg(f, rt), n1 = lse_read_reg(f, rt + 1u);
        uint64_t old0 = 0, old1 = 0;
        if ((addr & (uint64_t)(reg_bytes * 2u - 1u)) != 0ULL ||
            !v8_lse_casp_aligned_try((volatile void *)addr, reg_bytes, c0, c1, n0, n1, &old0, &old1, 4u)) {
            uint64_t meta = (uint64_t)reg_bytes | (2ULL << 8);
            hvc_lse_el2(addr, meta, c0, c1, n0, n1, &old0, &old1);
        }
        lse_write_reg(f, rs, old0);
        lse_write_reg(f, rs + 1u, old1);
        f->elr += 4ULL;
        return 1;
    }

    if ((w & 0x3fa07c00u) == 0x08a07c00u) {
        if (!el1_writable(addr, bytes)) return 0;
        uint64_t cmp_v = lse_read_reg(f, rs);
        uint64_t new_v = lse_read_reg(f, rt);
        uint64_t old_v = 0;
        if ((addr & (uint64_t)(bytes - 1u)) != 0ULL ||
            !v8_lse_cas_aligned_try((volatile void *)addr, bytes, cmp_v, new_v, &old_v, 4u)) {
            uint64_t meta = (uint64_t)bytes;
            hvc_lse_el2(addr, meta, cmp_v, new_v, 0ULL, 0ULL, &old_v, 0);
        }
        lse_write_reg(f, rs, old_v);
        f->elr += 4ULL;
        return 1;
    }

    if ((w & 0x3f20fc00u) == 0x38208000u || (w & 0x3f208c00u) == 0x38200000u) {
        uint32_t opc = ((w & 0x3f20fc00u) == 0x38208000u) ? 8u : ((w >> 12) & 7u);
        if (!el1_writable(addr, bytes)) return 0;
        uint64_t op_v = lse_read_reg(f, rs);
        uint64_t old_v = 0;
        if ((addr & (uint64_t)(bytes - 1u)) != 0ULL ||
            !v8_lse_rmw_aligned_try((volatile void *)addr, bytes, opc, op_v, &old_v, 4u)) {
            uint64_t meta = (uint64_t)bytes | (1ULL << 8) | ((uint64_t)opc << 16);
            hvc_lse_el2(addr, meta, op_v, 0ULL, 0ULL, 0ULL, &old_v, 0);
        }
        lse_write_reg(f, rt, old_v);
        f->elr += 4ULL;
        return 1;
    }

    return crypto_emulate(f, w);
}
