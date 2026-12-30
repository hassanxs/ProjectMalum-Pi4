// SPDX-License-Identifier: MIT
/* EL1 test for the Raspberry Pi 4's EL2 stub: the path Apple's kernel will take, without any of Apple's files. It runs
 * at 0x40000000 under stage 2 and the shadow MMU.
 *   1. HVC reaches the stub (PSCI_VERSION, PSCI_FEATURES, Malum's breadcrumb).
 *   2. The virtual timer's interrupt (PPI 27) reaches EL1 through the GIC-400, ten times; the counter's rate against
 *      the chip's 1 MHz system timer.
 *   3. 16 KiB pages, as Apple's kernel uses them on a CPU that has none: ID_AA64MMFR0_EL1 must offer them, then the
 *      test builds 16 KiB tables like the kernel's (47-bit, three levels), turns the MMU on through the trapped
 *      registers, reads through 16 KiB pages and a 32 MiB block, maps a TTBR1 page, changes a live page-table entry
 *      (stage 2 write-protects it, EL2 copies the change), and takes a translation fault for a removed page.
 *   4. PSCI SYSTEM_RESET through the stub restarts the board. */
#include <stdint.h>

#define PI4_UART_BASE   0xFE201000UL
#define PI4_GICC_BASE   0xFF842000UL
#define PI4_SYSTIMER_LO 0xFE003004UL
#define TIMER_INTID     27u
#define TICKS           10u

static inline uint32_t rd32(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline void wr32(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
#define SYSREG(name) ({ uint64_t _v; __asm__ volatile("mrs %0, " #name : "=r"(_v)); _v; })

static void putc_(char c) {
    while (rd32(PI4_UART_BASE + 0x18) & (1u << 5)) {}
    wr32(PI4_UART_BASE, (uint32_t)(unsigned char)c);
}

static void puts_(const char *s) {
    for (; *s; s++) {
        if (*s == '\n') putc_('\r');
        putc_(*s);
    }
}

static void dec(uint64_t v) {
    char b[21];
    int i = 20;
    b[i] = 0;
    do {
        b[--i] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    puts_(b + i);
}

static void hex(uint64_t v) {
    puts_("0x");
    int started = 0;
    for (int i = 60; i >= 0; i -= 4) {
        unsigned d = (v >> i) & 15;
        if (d || started || i == 0) {
            putc_("0123456789abcdef"[d]);
            started = 1;
        }
    }
}

static uint64_t hvc(uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3) {
    register uint64_t x0 __asm__("x0") = fid;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    __asm__ volatile("hvc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : : "memory");
    return x0;
}

static uint32_t g_failures;

static void check(const char *what, int ok) {
    puts_(ok ? "[PI4-EL1]   ok   " : "[PI4-EL1]   FAIL ");
    puts_(what);
    puts_("\n");
    if (!ok) g_failures++;
}

/* ---- 1, 2: calls and the timer -------------------------------------------------------------------------------- */

static volatile uint32_t g_ticks;
static uint64_t g_period;

void el1_test_irq(void) {
    const uint32_t iar = rd32(PI4_GICC_BASE + 0x00C);
    const uint32_t intid = iar & 0x3ffu;
    if (intid == TIMER_INTID) {
        g_ticks++;
        if (g_ticks < TICKS) __asm__ volatile("msr cntv_tval_el0, %0" ::"r"(g_period));
        else __asm__ volatile("msr cntv_ctl_el0, %0" ::"r"(2ULL));
    }
    if (intid < 1020u) wr32(PI4_GICC_BASE + 0x010, iar);
}

static void test_calls_and_timer(void) {
    puts_("[PI4-EL1] calls and timer\n");
    check("PSCI_VERSION is 1.1", hvc(0x84000000ULL, 0, 0, 0) == 0x10001ULL);
    check("PSCI_FEATURES(SYSTEM_RESET) is supported", hvc(0x8400000aULL, 0x84000009ULL, 0, 0) == 0);
    hvc(0x77770003ULL, 0x4c31, 0x1234, 0x5678);

    g_period = 240000ULL; /* 10 ms at 24 MHz */
    const uint32_t us0 = rd32(PI4_SYSTIMER_LO);
    const uint64_t ct0 = SYSREG(cntvct_el0);
    __asm__ volatile("msr cntv_tval_el0, %0\nmsr cntv_ctl_el0, %1\nisb" ::"r"(g_period), "r"(1ULL));
    __asm__ volatile("msr daifclr, #2");
    while (g_ticks < TICKS && rd32(PI4_SYSTIMER_LO) - us0 < 2000000u) __asm__ volatile("wfi");
    __asm__ volatile("msr daifset, #2");
    const uint64_t ct = SYSREG(cntvct_el0) - ct0;
    const uint32_t us = rd32(PI4_SYSTIMER_LO) - us0;
    check("10 virtual timer interrupts through the GIC-400", g_ticks == TICKS);
    const uint64_t khz = us ? ct * 1000 / us : 0;
    puts_("[PI4-EL1]        counter at ");
    dec(khz / 1000);
    putc_('.');
    putc_((char)('0' + khz / 100 % 10));
    putc_((char)('0' + khz / 10 % 10));
    putc_((char)('0' + khz % 10));
    puts_(" MHz\n");
}

/* ---- 3: 16 KiB pages ------------------------------------------------------------------------------------------ */

/* Descriptors, 16 KiB granule. AttrIndx 0 = Normal WBWA, 1 = Device-nGnRnE (MAIR below). */
#define D_TABLE   3ULL
#define D_BLOCK   1ULL
#define D_PAGE    3ULL
#define D_AF      (1ULL << 10)
#define D_ISH     (3ULL << 8)
#define D_NORMAL  (0ULL << 2 | D_ISH | D_AF)
#define D_DEVICE  (1ULL << 2 | D_AF)
#define D_XN      (3ULL << 53) /* UXN | PXN */
#define OA_16K    0x0000ffffffffc000ULL

#define BLOCK_32M (1ULL << 25)
#define PAGE_16K  (1ULL << 14)

/* VA[46:36] -> L1, VA[35:25] -> L2, VA[24:14] -> L3; 2048 entries a table. */
#define L1_IDX(va) (((uint64_t)(va) >> 36) & 0x7ffu)
#define L2_IDX(va) (((uint64_t)(va) >> 25) & 0x7ffu)
#define L3_IDX(va) (((uint64_t)(va) >> 14) & 0x7ffu)

static uint64_t ttbr0_l1[2048] __attribute__((aligned(16384)));
static uint64_t ttbr0_l2_low[2048] __attribute__((aligned(16384)));  /* VA 0..64 GiB: identity blocks */
static uint64_t ttbr0_l2_test[2048] __attribute__((aligned(16384))); /* VA 64..128 GiB: the test pages */
static uint64_t ttbr0_l3_test[2048] __attribute__((aligned(16384)));
static uint64_t ttbr1_l1[2048] __attribute__((aligned(16384)));
static uint64_t ttbr1_l2[2048] __attribute__((aligned(16384)));
static uint64_t ttbr1_l3[2048] __attribute__((aligned(16384)));
static uint64_t page_a[2048] __attribute__((aligned(16384))); /* 16 KiB each */
static uint64_t page_b[2048] __attribute__((aligned(16384)));

#define TEST_VA   0x0000001000000000ULL /* in TTBR0, L1 index 1 */
#define HIGH_VA   0xffffc00000000000ULL /* in TTBR1 (T1SZ 17: 0xffff800000000000 and up) */

static volatile uint32_t g_expect_fault;
static volatile uint64_t g_fault_esr, g_fault_far;

/* Called for a synchronous exception at EL1; returns 1 if it was the expected one, so the instruction is skipped. */
uint64_t el1_test_sync(uint64_t esr, uint64_t far) {
    if (!g_expect_fault) return 0;
    g_expect_fault = 0;
    g_fault_esr = esr;
    g_fault_far = far;
    return 1;
}

void el1_test_bad(uint64_t esr, uint64_t elr, uint64_t far) {
    puts_("\n[PI4-EL1] unexpected exception ESR=");
    hex(esr);
    puts_(" ELR=");
    hex(elr);
    puts_(" FAR=");
    hex(far);
    puts_("\n");
}

static inline uint64_t rd64(uint64_t va) { return *(volatile uint64_t *)va; }

static void tlbi_va(uint64_t va) {
    __asm__ volatile("dsb ishst\ntlbi vae1is, %0\ndsb ish\nisb" ::"r"(va >> 12) : "memory");
}

static void test_16k(void) {
    puts_("[PI4-EL1] 16 KiB pages\n");
    const uint64_t mmfr0 = SYSREG(id_aa64mmfr0_el1);
    puts_("[PI4-EL1]        ID_AA64MMFR0_EL1 as EL1 sees it = ");
    hex(mmfr0);
    puts_("\n");
    check("ID_AA64MMFR0_EL1 offers 16 KiB pages (TGran16 = 1)", ((mmfr0 >> 20) & 0xf) == 1);

    for (uint32_t i = 0; i < 2048; ++i) {
        page_a[i] = 0xa000000000000000ULL | i;
        page_b[i] = 0xb000000000000000ULL | i;
    }
    /* Identity: this code and its data (0x40000000..0x42000000), and the peripherals (0xFE000000..0x100000000). */
    ttbr0_l1[L1_IDX(0)] = (uint64_t)(uintptr_t)ttbr0_l2_low | D_TABLE;
    ttbr0_l2_low[L2_IDX(0x40000000ULL)] = 0x40000000ULL | D_NORMAL | D_BLOCK;
    ttbr0_l2_low[L2_IDX(0xFE000000ULL)] = 0xFE000000ULL | D_DEVICE | D_XN | D_BLOCK;
    /* TEST_VA: page 0 -> page_a, page 1 -> page_b, read-only would also work; plain read/write here. */
    ttbr0_l1[L1_IDX(TEST_VA)] = (uint64_t)(uintptr_t)ttbr0_l2_test | D_TABLE;
    ttbr0_l2_test[L2_IDX(TEST_VA)] = (uint64_t)(uintptr_t)ttbr0_l3_test | D_TABLE;
    ttbr0_l3_test[L3_IDX(TEST_VA)] = (uint64_t)(uintptr_t)page_a | D_NORMAL | D_XN | D_PAGE;
    ttbr0_l3_test[L3_IDX(TEST_VA + PAGE_16K)] = (uint64_t)(uintptr_t)page_b | D_NORMAL | D_XN | D_PAGE;
    /* HIGH_VA in TTBR1 -> page_b. */
    ttbr1_l1[L1_IDX(HIGH_VA)] = (uint64_t)(uintptr_t)ttbr1_l2 | D_TABLE;
    ttbr1_l2[L2_IDX(HIGH_VA)] = (uint64_t)(uintptr_t)ttbr1_l3 | D_TABLE;
    ttbr1_l3[L3_IDX(HIGH_VA)] = (uint64_t)(uintptr_t)page_b | D_NORMAL | D_XN | D_PAGE;
    __asm__ volatile("dsb ish" ::: "memory");

    /* What Apple's kernel writes: TG0 = 16 KiB (0b10), TG1 = 16 KiB (0b01), T0SZ = T1SZ = 17 (47-bit), WBWA inner
     * shareable walks, IPS 40-bit. Each write traps to EL2, which hands the CPU 4 KiB equivalents. */
    const uint64_t tcr = 17ULL | (1ULL << 8) | (1ULL << 10) | (3ULL << 12) | (2ULL << 14) |
                         (17ULL << 16) | (1ULL << 24) | (1ULL << 26) | (3ULL << 28) | (1ULL << 30) | (2ULL << 32);
    __asm__ volatile("msr mair_el1, %0" ::"r"(0x00ffULL));
    __asm__ volatile("msr tcr_el1, %0" ::"r"(tcr));
    __asm__ volatile("msr ttbr0_el1, %0" ::"r"((uint64_t)(uintptr_t)ttbr0_l1));
    __asm__ volatile("msr ttbr1_el1, %0" ::"r"((uint64_t)(uintptr_t)ttbr1_l1));
    __asm__ volatile("isb");
    const uint64_t sctlr = 0x30d00800ULL | (1ULL << 0) | (1ULL << 2) | (1ULL << 12); /* M, C, I */
    __asm__ volatile("msr sctlr_el1, %0\nisb" ::"r"(sctlr));
    check("MMU on with 16 KiB tables, still running (identity 32 MiB block)", (SYSREG(sctlr_el1) & 1) == 1);
    puts_("[PI4-EL1]        TCR_EL1 the CPU has = ");
    hex(SYSREG(tcr_el1));
    puts_(", TTBR0_EL1 = ");
    hex(SYSREG(ttbr0_el1));
    puts_("\n");

    check("16 KiB page 0 reads page A", rd64(TEST_VA) == page_a[0] && rd64(TEST_VA + 8 * 2047) == page_a[2047]);
    check("16 KiB page 1 reads page B", rd64(TEST_VA + PAGE_16K) == page_b[0] &&
                                            rd64(TEST_VA + PAGE_16K + 0x3ff8) == page_b[2047]);
    check("the 4 KiB parts of a 16 KiB page line up", rd64(TEST_VA + 0x1000) == page_a[512] &&
                                                         rd64(TEST_VA + 0x3000) == page_a[1536]);
    check("TTBR1 high page reads page B", rd64(HIGH_VA + 0x2008) == page_b[1025]);

    /* Writing through the mapping reaches the page. */
    *(volatile uint64_t *)(TEST_VA + 0x10) = 0x1234567812345678ULL;
    __asm__ volatile("dsb ish" ::: "memory");
    check("a write through page 0 lands in page A", page_a[2] == 0x1234567812345678ULL);

    /* Change a live entry: page 0 now -> page B. The table is write-protected in stage 2, so this store traps to EL2,
     * which updates the 4 KiB copy; then the TLB maintenance an OS does. */
    ttbr0_l3_test[L3_IDX(TEST_VA)] = (uint64_t)(uintptr_t)page_b | D_NORMAL | D_XN | D_PAGE;
    tlbi_va(TEST_VA);
    check("after remapping, page 0 reads page B", rd64(TEST_VA) == page_b[0] && rd64(TEST_VA + 0x3008) == page_b[1537]);

    /* Remove page 1: a read must fault at EL1 with a translation fault at level 3 (the guest's level, 16 KiB). */
    ttbr0_l3_test[L3_IDX(TEST_VA + PAGE_16K)] = 0;
    tlbi_va(TEST_VA + PAGE_16K);
    g_expect_fault = 1;
    (void)rd64(TEST_VA + PAGE_16K + 0x40);
    const uint64_t ec = g_fault_esr >> 26, dfsc = g_fault_esr & 0x3f;
    check("a removed page faults at EL1 (data abort, translation fault)",
          !g_expect_fault && ec == 0x25 && (dfsc & 0x3c) == 0x04);
    puts_("[PI4-EL1]        fault ESR = ");
    hex(g_fault_esr);
    puts_(", FAR = ");
    hex(g_fault_far);
    puts_("\n");
    g_expect_fault = 0;

    /* Back to MMU off for the reset call; the stub doesn't care, but leave things as found. */
    __asm__ volatile("msr sctlr_el1, %0\nisb" ::"r"(0x30d00800ULL));
}

void el1_test_main(uint64_t dtb) {
    (void)dtb;
    puts_("[PI4-EL1] running at EL");
    dec((SYSREG(CurrentEL) >> 2) & 3);
    puts_(", PC near ");
    hex((uint64_t)(uintptr_t)&el1_test_main);
    puts_("\n");
    test_calls_and_timer();
    test_16k();
    puts_(g_failures ? "[PI4-EL1] FAIL, checks failed: " : "[PI4-EL1] PASS, all checks\n");
    if (g_failures) {
        dec(g_failures);
        puts_("\n");
    }
    puts_("[PI4-EL1] PSCI SYSTEM_RESET\n");
    hvc(0x84000009ULL, 0, 0, 0);
    puts_("[PI4-EL1] SYSTEM_RESET returned\n");
}
