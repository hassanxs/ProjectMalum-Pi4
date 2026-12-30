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
 *   4. Load on the shadow MMU: code at EL0 with user pages and a kernel-only page; 300 address spaces under 8-bit
 *      ASIDs, more than its 256 root slots; two address spaces of about 22,400 shadow pages each, more together than
 *      its 40,960-page pool, so each evicts the other.
 *   5. PSCI SYSTEM_RESET through the stub restarts the board. */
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
    for (uint64_t pa = 0x40000000ULL; pa < 0x50000000ULL; pa += BLOCK_32M) /* the test and its tables */
        ttbr0_l2_low[L2_IDX(pa)] = pa | D_NORMAL | D_BLOCK;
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

}

/* ---- 4: load ---------------------------------------------------------------------------------------------------- */

typedef struct {
    uint64_t roots_built, evictions, root_loads, pool_bytes, faults;
} ShadowStats;

static ShadowStats shadow_stats(void) {
    register uint64_t x0 __asm__("x0") = 0x77770021ULL;
    register uint64_t x1 __asm__("x1"), x2 __asm__("x2"), x3 __asm__("x3"), x4 __asm__("x4"), x5 __asm__("x5");
    __asm__ volatile("hvc #0" : "+r"(x0), "=r"(x1), "=r"(x2), "=r"(x3), "=r"(x4), "=r"(x5) : : "memory");
    return (ShadowStats){x1, x2, x3, x4, x5};
}

static void print_stats(const char *when) {
    const ShadowStats st = shadow_stats();
    puts_("[PI4-EL1]        ");
    puts_(when);
    puts_(": roots built ");
    dec(st.roots_built);
    puts_(", evicted ");
    dec(st.evictions);
    puts_(", loads ");
    dec(st.root_loads);
    puts_(", pool peak ");
    dec(st.pool_bytes >> 20);
    puts_(" MiB, faults ");
    dec(st.faults);
    puts_("\n");
}

/* Tables and pages for the load tests: 16 KiB each, zeroed, inside the identity map (0x42000000..0x50000000). */
static uint64_t g_bump = 0x42000000ULL;

static uint64_t *alloc_16k(void) {
    if (g_bump + PAGE_16K > 0x50000000ULL) {
        puts_("[PI4-EL1] out of test memory\n");
        for (;;) __asm__ volatile("wfe");
    }
    uint64_t *p = (uint64_t *)g_bump;
    g_bump += PAGE_16K;
    for (uint32_t i = 0; i < 2048; ++i) p[i] = 0;
    return p;
}

static uint32_t us_now(void) { return rd32(PI4_SYSTIMER_LO); }

#define D_NG     (1ULL << 11)
#define AP_EL0RW (1ULL << 6)
#define AP_EL0RO (3ULL << 6)
#define D_PXN    (1ULL << 53)

extern uint64_t el0_call(uint64_t entry, uint64_t arg); /* returns x0; ESR in x1 (read below) */
extern const uint8_t el0_code_start[], el0_code_probe[], el0_code_end[];

static uint64_t el0_run(uint64_t entry, uint64_t arg, uint64_t *esr) {
    register uint64_t x0 __asm__("x0") = entry;
    register uint64_t x1 __asm__("x1") = arg;
    __asm__ volatile("bl el0_call"
                     : "+r"(x0), "+r"(x1)
                     :
                     : "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16",
                       "x17", "x18", "x30", "memory", "cc");
    *esr = x1;
    return x0;
}

#define USER_CODE_VA (TEST_VA + 4 * PAGE_16K)
#define USER_DATA_VA (TEST_VA + 5 * PAGE_16K)

static void test_el0(void) {
    puts_("[PI4-EL1] EL0 and user pages\n");
    uint64_t *code = alloc_16k(), *data = alloc_16k();
    const uint64_t len = (uint64_t)(el0_code_end - el0_code_start);
    for (uint64_t i = 0; i < len; ++i) ((volatile uint8_t *)code)[i] = el0_code_start[i];
    for (uint64_t a = (uint64_t)code; a < (uint64_t)code + len; a += 64) __asm__ volatile("dc cvau, %0" ::"r"(a));
    __asm__ volatile("dsb ish\nic iallu\ndsb ish\nisb" ::: "memory");
    data[0] = 41;
    /* Two new entries in a live table: each store traps to EL2. */
    ttbr0_l3_test[L3_IDX(USER_CODE_VA)] = (uint64_t)(uintptr_t)code | D_NORMAL | D_NG | AP_EL0RO | D_PXN | D_PAGE;
    ttbr0_l3_test[L3_IDX(USER_DATA_VA)] = (uint64_t)(uintptr_t)data | D_NORMAL | D_NG | AP_EL0RW | D_XN | D_PAGE;
    __asm__ volatile("dsb ish\nisb" ::: "memory");

    uint64_t esr = 0;
    const uint64_t r = el0_run(USER_CODE_VA, USER_DATA_VA, &esr);
    check("EL0 code ran from a user page and returned by SVC", (esr >> 26) == 0x15);
    check("EL0 read and wrote a user page (41 -> 42)", r == 42 && data[0] == 42);
    (void)el0_run(USER_CODE_VA + (uint64_t)(el0_code_probe - el0_code_start), TEST_VA + PAGE_16K * 0 + 8, &esr);
    const uint64_t dfsc = esr & 0x3f;
    check("EL0 read of a kernel-only page faults (permission fault)", (esr >> 26) == 0x24 && (dfsc & 0x3c) == 0x0c);
    puts_("[PI4-EL1]        EL0 fault ESR = ");
    hex(esr);
    puts_("\n");
}

/* Address spaces: TTBR0 roots with their own ASID. ASIDs are 8 bits (TCR_EL1.AS = 0) and reused as an OS would:
 * before an ASID goes to another root, TLBI ASIDE1IS drops what the TLB holds for it. */
#define SMALL_ROOTS 300u
#define SMALL_VA    0x0000003000000000ULL /* L1 index 3 */
#define ASIDS       250u
static uint64_t *g_small_l1[SMALL_ROOTS];
static uint64_t *g_small_data[SMALL_ROOTS];
static uint32_t g_asid_owner[ASIDS + 1];

static void load_ttbr0(uint64_t *l1, uint32_t owner) {
    const uint32_t asid = 1u + owner % ASIDS;
    if (g_asid_owner[asid] != owner + 1u) {
        __asm__ volatile("dsb ishst\ntlbi aside1is, %0\ndsb ish" ::"r"((uint64_t)asid << 48) : "memory");
        g_asid_owner[asid] = owner + 1u;
    }
    __asm__ volatile("msr ttbr0_el1, %0\nisb" ::"r"(((uint64_t)asid << 48) | (uint64_t)(uintptr_t)l1) : "memory");
}

static uint32_t check_small(uint32_t i) {
    load_ttbr0(g_small_l1[i], i);
    const uint64_t want = 0x5100000000000000ULL | i;
    return rd64(SMALL_VA + 0x18) == want && rd64(SMALL_VA + 0x3ff8) == ~want;
}

static void test_many_roots(void) {
    puts_("[PI4-EL1] ");
    dec(SMALL_ROOTS);
    puts_(" address spaces, ");
    dec(ASIDS);
    puts_(" ASIDs\n");
    for (uint32_t i = 0; i < SMALL_ROOTS; ++i) {
        uint64_t *l1 = alloc_16k(), *l2 = alloc_16k(), *l3 = alloc_16k(), *page = alloc_16k();
        page[3] = 0x5100000000000000ULL | i;
        page[2047] = ~page[3];
        l1[L1_IDX(0)] = (uint64_t)(uintptr_t)ttbr0_l2_low | D_TABLE; /* the same identity L2 in every space */
        l1[L1_IDX(SMALL_VA)] = (uint64_t)(uintptr_t)l2 | D_TABLE;
        l2[L2_IDX(SMALL_VA)] = (uint64_t)(uintptr_t)l3 | D_TABLE;
        l3[L3_IDX(SMALL_VA)] = (uint64_t)(uintptr_t)page | D_NORMAL | D_NG | D_XN | D_PAGE;
        g_small_l1[i] = l1;
        g_small_data[i] = page;
    }
    __asm__ volatile("dsb ish" ::: "memory");
    uint32_t good = 0, t0 = us_now();
    for (uint32_t i = 0; i < SMALL_ROOTS; ++i) {
        good += check_small(i);
        if (i % 64 == 63) hvc(0x77770003ULL, 0x5231, i, good); /* breadcrumb: also keeps the watchdog fed */
    }
    const uint32_t t1 = us_now();
    check("pass 1: each of 300 spaces sees its own page", good == SMALL_ROOTS);
    good = 0;
    for (uint32_t i = SMALL_ROOTS; i-- > 0;) good += check_small(i);
    check("pass 2 (reverse): each space still sees its own page", good == SMALL_ROOTS);
    good = 0;
    for (uint32_t k = 0; k < SMALL_ROOTS; ++k) good += check_small((k * 37u) % SMALL_ROOTS);
    const uint32_t t2 = us_now();
    check("pass 3 (stride 37): each space still sees its own page", good == SMALL_ROOTS);
    puts_("[PI4-EL1]        pass 1 took ");
    dec(t1 - t0);
    puts_(" us, passes 2 and 3 ");
    dec(t2 - t1);
    puts_(" us\n");
    print_stats("after 300 spaces");
    load_ttbr0(ttbr0_l1, 1000u);
}

/* Two big address spaces: 1,400 L3 tables each, with an entry in every 128-entry part, so each needs sixteen 4 KiB
 * copies per table: 22,400 pages and a few, 87.5 MiB. Both together don't fit the 160 MiB pool. */
#define BIG_TABLES 1400u
#define BIG_VA     0x0000002000000000ULL /* L1 index 2 */

static uint64_t *build_big(uint64_t *page) {
    uint64_t *l1 = alloc_16k(), *l2 = alloc_16k();
    l1[L1_IDX(0)] = (uint64_t)(uintptr_t)ttbr0_l2_low | D_TABLE;
    l1[L1_IDX(BIG_VA)] = (uint64_t)(uintptr_t)l2 | D_TABLE;
    for (uint32_t t = 0; t < BIG_TABLES; ++t) {
        uint64_t *l3 = alloc_16k();
        for (uint32_t part = 0; part < 16; ++part)
            l3[part * 128u] = (uint64_t)(uintptr_t)page | D_NORMAL | D_NG | D_XN | D_PAGE;
        l2[t] = (uint64_t)(uintptr_t)l3 | D_TABLE;
    }
    __asm__ volatile("dsb ish" ::: "memory");
    return l1;
}

static int check_big(uint64_t *l1, uint32_t owner, const uint64_t *page, uint32_t *took) {
    const uint32_t t0 = us_now();
    load_ttbr0(l1, owner); /* builds the shadow if it isn't there */
    *took = us_now() - t0;
    hvc(0x77770003ULL, 0x4231, owner, 0);
    int ok = 1;
    const uint32_t tables[] = {0, 1, 700, BIG_TABLES - 1};
    for (uint32_t k = 0; k < 4; ++k)
        for (uint32_t part = 0; part < 16; part += 5) {
            const uint64_t va = BIG_VA + (uint64_t)tables[k] * BLOCK_32M + (uint64_t)part * 128u * PAGE_16K;
            ok &= rd64(va + 0x20) == page[4];
        }
    return ok;
}

static void test_pool_eviction(void) {
    puts_("[PI4-EL1] two address spaces bigger than the pool together\n");
    uint64_t *page_x = alloc_16k(), *page_y = alloc_16k();
    page_x[4] = 0x5800000000000058ULL;
    page_y[4] = 0x5900000000000059ULL;
    uint64_t *x = build_big(page_x), *y = build_big(page_y);
    hvc(0x77770003ULL, 0x4230, 0, 0);
    print_stats("before");
    uint32_t took;
    const ShadowStats s0 = shadow_stats();
    check("space X reads through 1,400 tables", check_big(x, 2000u, page_x, &took));
    puts_("[PI4-EL1]        building X took ");
    dec(took);
    puts_(" us\n");
    check("space Y reads through 1,400 tables", check_big(y, 2001u, page_y, &took));
    puts_("[PI4-EL1]        building Y took ");
    dec(took);
    puts_(" us\n");
    const ShadowStats s1 = shadow_stats();
    check("building Y evicted X's shadow (pool full)", s1.evictions > s0.evictions);
    check("back to X: rebuilt, still right", check_big(x, 2000u, page_x, &took));
    check("back to Y: rebuilt, still right", check_big(y, 2001u, page_y, &took));
    const ShadowStats s2 = shadow_stats();
    check("each switch rebuilt the other space", s2.roots_built >= s1.roots_built + 2);
    print_stats("after");
    load_ttbr0(ttbr0_l1, 1000u);
    check("the first space still works after all evictions", rd64(TEST_VA + 0x18) == page_b[3]);
    uint32_t good = 0;
    for (uint32_t i = 0; i < SMALL_ROOTS; i += 23) good += check_small(i);
    check("a sample of the 300 spaces still works after all evictions", good == (SMALL_ROOTS + 22) / 23);
    load_ttbr0(ttbr0_l1, 1000u);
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
    test_el0();
    test_many_roots();
    test_pool_eviction();
    print_stats("at the end");
    __asm__ volatile("msr sctlr_el1, %0\nisb" ::"r"(0x30d00800ULL)); /* MMU off before the reset call */
    puts_(g_failures ? "[PI4-EL1] FAIL, checks failed: " : "[PI4-EL1] PASS, all checks\n");
    if (g_failures) {
        dec(g_failures);
        puts_("\n");
    }
    puts_("[PI4-EL1] PSCI SYSTEM_RESET\n");
    hvc(0x84000009ULL, 0, 0, 0);
    puts_("[PI4-EL1] SYSTEM_RESET returned\n");
}
