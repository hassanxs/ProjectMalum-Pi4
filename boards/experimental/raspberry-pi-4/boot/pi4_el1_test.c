// SPDX-License-Identifier: MIT
/* EL1 test for the Raspberry Pi 4's EL2 stub: checks the path Apple's kernel will take, without any of Apple's files.
 *   1. It runs at EL1, and HVC reaches the stub: PSCI_VERSION, PSCI_FEATURES and Malum's breadcrumb.
 *   2. The virtual timer's interrupt (PPI 27) reaches EL1 through the GIC-400, ten times, and WFI waits for it.
 *   3. The counter's real rate, against the chip's 1 MHz system timer, which the prescaler doesn't touch.
 *   4. PSCI SYSTEM_RESET through the stub restarts the board.
 * MMU and caches stay off; device memory is reached directly. */
#include <stdint.h>

#define PI4_UART_BASE   0xFE201000UL
#define PI4_GICC_BASE   0xFF842000UL
#define PI4_SYSTIMER_LO 0xFE003004UL /* 1 MHz free-running counter, low 32 bits */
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

static volatile uint32_t g_ticks;
static uint64_t g_period; /* counter ticks between interrupts */

void el1_test_bad(uint64_t esr, uint64_t elr, uint64_t far) {
    puts_("\n[PI4-EL1] unexpected exception ESR=");
    hex(esr);
    puts_(" ELR=");
    hex(elr);
    puts_(" FAR=");
    hex(far);
    puts_("\n");
}

void el1_test_irq(void) {
    const uint32_t iar = rd32(PI4_GICC_BASE + 0x00C);
    const uint32_t intid = iar & 0x3ffu;
    if (intid == TIMER_INTID) {
        g_ticks++;
        if (g_ticks < TICKS) __asm__ volatile("msr cntv_tval_el0, %0" ::"r"(g_period));
        else __asm__ volatile("msr cntv_ctl_el0, %0" ::"r"(2ULL)); /* masked */
    }
    if (intid < 1020u) wr32(PI4_GICC_BASE + 0x010, iar);
}

void el1_test_main(uint64_t dtb) {
    (void)dtb;
    puts_("[PI4-EL1] running at EL");
    dec((SYSREG(CurrentEL) >> 2) & 3);
    puts_("\n");

    puts_("[PI4-EL1] HVC PSCI_VERSION = ");
    hex(hvc(0x84000000ULL, 0, 0, 0));
    puts_(", PSCI_FEATURES(SYSTEM_RESET) = ");
    hex(hvc(0x8400000aULL, 0x84000009ULL, 0, 0));
    puts_("\n");
    hvc(0x77770003ULL, 0x4c31, 0x1234, 0x5678); /* breadcrumb: "L1" */

    /* 10 interrupts 10 ms apart at 24 MHz, timed against the 1 MHz system timer. */
    g_period = 240000ULL;
    const uint32_t us0 = rd32(PI4_SYSTIMER_LO);
    const uint64_t ct0 = SYSREG(cntvct_el0);
    __asm__ volatile("msr cntv_tval_el0, %0\nmsr cntv_ctl_el0, %1\nisb" ::"r"(g_period), "r"(1ULL));
    __asm__ volatile("msr daifclr, #2"); /* IRQs on */
    uint32_t wfi = 0;
    while (g_ticks < TICKS) {
        const uint32_t us = rd32(PI4_SYSTIMER_LO);
        if (us - us0 > 2000000u) break; /* 2 s without the interrupts: give up */
        __asm__ volatile("wfi");
        wfi++;
    }
    __asm__ volatile("msr daifset, #2");
    const uint64_t ct = SYSREG(cntvct_el0) - ct0;
    const uint32_t us = rd32(PI4_SYSTIMER_LO) - us0;

    puts_("[PI4-EL1] timer interrupts: ");
    dec(g_ticks);
    puts_(" of ");
    dec(TICKS);
    puts_(", WFI returned ");
    dec(wfi);
    puts_(" times\n");
    puts_("[PI4-EL1] counter ran ");
    dec(ct);
    puts_(" ticks in ");
    dec(us);
    puts_(" us: ");
    const uint64_t khz = us ? ct * 1000 / us : 0; /* ticks per ms */
    dec(khz / 1000);
    putc_('.');
    putc_((char)('0' + khz / 100 % 10));
    putc_((char)('0' + khz / 10 % 10));
    putc_((char)('0' + khz % 10));
    puts_(" MHz\n");
    puts_(g_ticks == TICKS ? "[PI4-EL1] PASS\n" : "[PI4-EL1] FAIL: the timer's interrupt didn't arrive\n");

    puts_("[PI4-EL1] PSCI SYSTEM_RESET\n");
    hvc(0x84000009ULL, 0, 0, 0);
    puts_("[PI4-EL1] SYSTEM_RESET returned\n");
}
