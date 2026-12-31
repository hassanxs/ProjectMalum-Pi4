// SPDX-License-Identifier: MIT
// QEMU raspi4b check for PI4-PORTING-PLAN.md M0: does QEMU's Cortex-A72 behave like the real BCM2711?
// 1. Print the ID registers (compare with m0/pi4-8gb/idregs.txt).
// 2. Execute LSE, LDAPR, MSR PAN and AESE, which the real A72 does not have, and report whether each traps.
// 3. Turn on the MMU at the current EL (EL2 or EL3) with TG0 = 16 KiB and see how QEMU walks the table.
//    The table is built so that a 16 KiB walk and a 4 KiB walk give different results (see check_16k()).
#include <stdint.h>

#define UART_BASE 0xFE201000UL /* BCM2711 PL011 UART0, QEMU raspi4b's first serial port */

volatile uint64_t trap_esr;
volatile uint64_t trap_count;
extern char vectors[];

static void putc_(char c) {
    volatile uint32_t *dr = (volatile uint32_t *)(UART_BASE + 0x00);
    volatile uint32_t *fr = (volatile uint32_t *)(UART_BASE + 0x18);
    while (*fr & (1u << 5)) {}
    *dr = (uint32_t)(unsigned char)c;
}

void uart_puts(const char *s) {
    while (*s) {
        if (*s == '\n') putc_('\r');
        putc_(*s++);
    }
}

static void puthex(uint64_t v) {
    uart_puts("0x");
    for (int i = 60; i >= 0; i -= 4) putc_("0123456789abcdef"[(v >> i) & 15]);
}

static void kv(const char *k, uint64_t v) {
    uart_puts(k);
    uart_puts("=");
    puthex(v);
    uart_puts("\n");
}

#define MRS(name) ({ uint64_t v_; __asm__ volatile("mrs %0, " name : "=r"(v_)); v_; })

static uint64_t current_el(void) { return MRS("CurrentEL") >> 2; }

/* Runs one encoding through a function pointer so the trap handler's ELR+4 lands on the RET. */
static uint32_t probe_buf[2] __attribute__((aligned(8)));
static volatile uint32_t atomic_word = 5;

static void try_insn(const char *name, uint32_t insn) {
    probe_buf[0] = insn;
    probe_buf[1] = 0xd65f03c0; /* ret */
    __asm__ volatile("dc cvau, %0; dsb ish; ic ivau, %0; dsb ish; isb" ::"r"(probe_buf) : "memory");
    trap_count = 0;
    trap_esr = 0;
    register uint64_t x0 __asm__("x0") = (uint64_t)&atomic_word;
    register uint64_t x1 __asm__("x1") = 1;
    register uint64_t x2 __asm__("x2") = 0;
    __asm__ volatile("blr %3" : "+r"(x0), "+r"(x1), "+r"(x2) : "r"(probe_buf) : "x30", "memory");
    uart_puts(name);
    if (trap_count) {
        uart_puts(": TRAPS, ESR=");
        puthex(trap_esr);
        uart_puts(" EC=");
        puthex(trap_esr >> 26);
        uart_puts("\n");
    } else {
        uart_puts(": runs\n");
    }
}

/*
 * The table at 'tt' is read as the start-level table for T0SZ = 28 (36-bit VA):
 *   16 KiB granule: level 2, 2048 entries of 32 MiB.  4 KiB granule: level 1, 64 entries of 1 GiB.
 * Entry 0 maps PA 0 in both readings (code and stack stay identity-mapped). Entry 1 maps PA 0x10000000.
 * VA 0x02000000 is entry 1 under 16 KiB (-> PA 0x10000000, MARK_B) but still entry 0 under 4 KiB
 * (-> PA 0x02000000, MARK_A).
 * The UART stays mapped as Device memory in both readings: 16 KiB entry 127 (VA 0xFE000000) and 4 KiB entry 3
 * (VA 0xC0000000, 1 GiB). Each reading ignores the other's entry, or maps it somewhere unused.
 */
static uint64_t tt[2048] __attribute__((aligned(16384)));
#define MARK_A 0xA4A4A4A4A4A4A4A4ULL
#define MARK_B 0xB16B16B16B16B16BULL
#define BLOCK_ATTR (1ULL << 10 | 3ULL << 8 | 1ULL) /* AF, inner shareable, AttrIndx 0 (Normal), block */
#define DEVICE_ATTR (1ULL << 10 | 1ULL << 2 | 1ULL) /* AF, AttrIndx 1 (Device-nGnRnE), block */
#define MAIR_VALUE 0x00ffULL                          /* attr0 Normal WB, attr1 Device-nGnRnE */

static void check_16k(uint64_t el) {
    if (el != 2 && el != 3) {
        uart_puts("16K test: skipped, needs EL2 or EL3\n");
        return;
    }
    *(volatile uint64_t *)0x02000000UL = MARK_A;
    *(volatile uint64_t *)0x10000000UL = MARK_B;
    for (int i = 0; i < 2048; i++) tt[i] = 0;
    tt[0] = 0x00000000ULL | BLOCK_ATTR;
    tt[1] = 0x10000000ULL | BLOCK_ATTR;
    tt[3] = 0xC0000000ULL | DEVICE_ATTR;
    tt[127] = 0xFE000000ULL | DEVICE_ATTR;
    __asm__ volatile("dsb sy" ::: "memory");

    /* TCR_EL2 (E2H = 0) and TCR_EL3 share this layout: RES1 bits 31 and 23, PS = 40 bits, TG0 = 16 KiB. */
    uint64_t tcr = (1ULL << 31) | (1ULL << 23) | (2ULL << 16) | (2ULL << 14) | (3ULL << 12) | (1ULL << 10) |
                   (1ULL << 8) | 28;
    trap_count = 0;
    if (el == 2) {
        __asm__ volatile("msr mair_el2, %0; msr tcr_el2, %1; msr ttbr0_el2, %2; isb; tlbi alle2; dsb sy; isb"
                         ::"r"(MAIR_VALUE), "r"(tcr), "r"((uint64_t)tt) : "memory");
        kv("TCR_EL2 written", tcr);
        kv("TCR_EL2 read back", MRS("tcr_el2"));
        uint64_t sctlr = MRS("sctlr_el2");
        __asm__ volatile("msr sctlr_el2, %0; isb" ::"r"(sctlr | 1) : "memory");
    } else {
        __asm__ volatile("msr mair_el3, %0; msr tcr_el3, %1; msr ttbr0_el3, %2; isb; tlbi alle3; dsb sy; isb"
                         ::"r"(MAIR_VALUE), "r"(tcr), "r"((uint64_t)tt) : "memory");
        kv("TCR_EL3 written", tcr);
        kv("TCR_EL3 read back", MRS("tcr_el3"));
        uint64_t sctlr = MRS("sctlr_el3");
        __asm__ volatile("msr sctlr_el3, %0; isb" ::"r"(sctlr | 1) : "memory");
    }
    uint64_t seen = *(volatile uint64_t *)0x02000000UL;
    kv("value at VA 0x02000000 with MMU on", seen);
    if (trap_count)
        kv("16K test: the access TRAPPED, ESR", trap_esr);
    else if (seen == MARK_B)
        uart_puts("16K test: QEMU WALKED THE TABLE AS 16 KiB (more permissive than the real A72)\n");
    else if (seen == MARK_A)
        uart_puts("16K test: QEMU walked the table as 4 KiB, as the real A72 must (16 KiB unsupported)\n");
    else
        uart_puts("16K test: unexpected value\n");
}

int main(void) {
    uint64_t el = current_el();
    uart_puts("\n=== QEMU raspi4b Cortex-A72 check ===\n");
    kv("CurrentEL", el);
    if (el == 3) __asm__ volatile("msr vbar_el3, %0; isb" ::"r"(vectors));
    else if (el == 2) __asm__ volatile("msr vbar_el2, %0; isb" ::"r"(vectors));
    else __asm__ volatile("msr vbar_el1, %0; isb" ::"r"(vectors));

    kv("MIDR_EL1", MRS("S3_0_C0_C0_0"));
    kv("ID_AA64PFR0_EL1", MRS("S3_0_C0_C4_0"));
    kv("ID_AA64ISAR0_EL1", MRS("S3_0_C0_C6_0"));
    kv("ID_AA64ISAR1_EL1", MRS("S3_0_C0_C6_1"));
    kv("ID_AA64MMFR0_EL1", MRS("S3_0_C0_C7_0"));
    kv("ID_AA64MMFR1_EL1", MRS("S3_0_C0_C7_1"));
    kv("ID_AA64MMFR2_EL1", MRS("S3_0_C0_C7_2"));
    kv("CTR_EL0", MRS("S3_3_C0_C0_1"));
    kv("CNTFRQ_EL0", MRS("S3_3_C14_C0_0"));

    try_insn("NOP (control)        ", 0xd503201f);
    try_insn("LDADD w1, w2, [x0]   ", 0xb8210002);
    try_insn("CAS w1, w2, [x0]     ", 0x88a17c02);
    try_insn("LDAPR w2, [x0]       ", 0xb8bfc002);
    try_insn("MSR PAN, #1          ", 0xd500419f);
    try_insn("AESE v0.16b, v1.16b  ", 0x4e284820);
    try_insn("CRC32B w2, w1, w0 (A72 has it)", 0x1ac04022);

    check_16k(el);
    uart_puts("=== done ===\n");
    return 0;
}
