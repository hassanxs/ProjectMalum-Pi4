// SPDX-License-Identifier: MIT
/* EL2 stub for the Raspberry Pi 4 (BCM2711, 4 x Cortex-A72 r0p3): what Apple's kernel asks of a hypervisor, on the
 * Pi 4's GIC-400, PL011 and watchdog. The shape follows boards/raspberry-pi-5/boot/malum_el2.c, which runs on the
 * same GIC-400. What differs from the Pi 5:
 *   - The firmware's own armstub runs at EL3, not TF-A: there is no PSCI below us. SYSTEM_RESET uses the power
 *     manager's watchdog; CPU_ON is not there yet (the firmware's spin table will do).
 *   - The counter runs at 54 MHz from the crystal. EL2 sets the local prescaler for 24 MHz (measured on the board:
 *     the write takes effect from EL2), but CNTFRQ_EL0 can only be written at EL3 and still says 54 MHz.
 *   - The A72 has no 16 KiB pages, LSE or LRCPC. EL2 runs the shadow MMU (pi4_shadow_mmu.c, Pumila's, with the
 *     Pi 4's layout): stage 2 on, the guest's translation registers and TLB maintenance trapped, its 16 KiB tables
 *     copied into 4 KiB ones. Until Apple's kernel can run, the stub enters a test program at EL1 (pi4_el1_test.c),
 *     copied to 0x40000000, where the kernel will be.
 * Written from general knowledge of the Arm architecture and the Pi 5's stub; the Pi 4's addresses were measured on
 * the board (README.md). */
#include <stdint.h>

#include "pi4_shadow_mmu.h"

#define PI4_UART_BASE       0xFE201000UL /* PL011 UART0, on GPIO 14/15 with dtoverlay=disable-bt */
#define PI4_GICD_BASE       0xFF841000UL
#define PI4_GICC_BASE       0xFF842000UL
#define PI4_LOCAL_PRESCALER 0xFF800008UL
#define PI4_PM_BASE         0xFE100000UL /* power manager and its watchdog */
#define PM_RSTC             0x1cu
#define PM_WDOG             0x24u
#define PM_PASSWORD         0x5a000000u
#define PM_FULL_RESET       0x20u
#define PRESCALER_24MHZ     0x38E38E39u  /* 2^31 * 24 / 54 */

#define MAX_CPUS 4

#define HCR_VM    (1ULL << 0)
#define HCR_IMO   (1ULL << 4)
#define HCR_SWIO  (1ULL << 1)
#define HCR_DC    (1ULL << 12)
#define HCR_TWI   (1ULL << 13)
#define HCR_TWE   (1ULL << 14)
#define HCR_TID3  (1ULL << 18)
#define HCR_TSC   (1ULL << 19)
#define HCR_TIDCP (1ULL << 20)
#define HCR_TTLB  (1ULL << 25)
#define HCR_TVM   (1ULL << 26)
#define HCR_RW    (1ULL << 31)

#define GUEST_ENTRY_PA 0x40000000ULL /* the EL1 test, when no kernel was loaded */
/* What pack_pi4.py makes and the firmware loads as initramfs: a plan, then the pieces. */
#define STAGE_PA   0x10000000ULL
#define PLAN_MAGIC 0x4D344950u /* "PI4M" */
#define PLAN_MOST  32u
struct pi4_copy { uint64_t dest, offset, bytes; };
struct pi4_plan { uint32_t magic, count; uint64_t entry, boot_args; struct pi4_copy copy[PLAN_MOST]; };
#define MALUM_HVC_PT_ATOMIC 0x77770010ULL /* an atomic on a page table (shadow_mmu_lse_hvc) */
#define MALUM_HVC_REFETCH   0x77770001ULL /* EL0_UNHANDLED; the shim's lookup reports too */
/* The Pi 4 stub's own: the shadow MMU's counters, for tests. x1 = roots built, x2 = evictions, x3 = root loads,
 * x4 = peak shadow pool use in bytes, x5 = faults the shadow MMU counted. */
#define PI4_HVC_SHADOW_STATS 0x77770021ULL

#define PSCI_VERSION       0x84000000ULL
#define PSCI_CPU_ON        0xc4000003ULL
#define PSCI_CPU_ON_32     0x84000003ULL
#define PSCI_CPU_OFF       0x84000002ULL
#define PSCI_AFFINITY_INFO 0xc4000004ULL
#define PSCI_SYSTEM_OFF    0x84000008ULL
#define PSCI_SYSTEM_RESET  0x84000009ULL
#define PSCI_FEATURES      0x8400000aULL
#define PSCI_NOT_SUPPORTED ((uint64_t)-1LL)

/* Malum's own HVCs, as the Pi 5's stub answers them (boards/raspberry-pi-5/boot/malum_el2.c). */
#define MALUM_HVC_TIMER_RELAY_ACK 0x77770007ULL
#define MALUM_HVC_BREADCRUMB      0x77770003ULL

_Static_assert(sizeof(TrapFrame) == 272, "TrapFrame must match SAVE_REGS in pi4_el2.S");

static inline uint32_t rd32(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline void wr32(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
#define SYSREG(name) ({ uint64_t _v; __asm__ volatile("mrs %0, " #name : "=r"(_v)); _v; })

/* EL2 shares the PL011 with the kernel. While the kernel has it switched off (CR without UARTEN and TXE, as during
 * its own set-up) a character would never leave and the FIFO would fill for good: drop it instead. The wait for room
 * is bounded for the same reason. */
static void uart_putc_raw(char c);

/* With four cores in EL2, their lines came out mixed character by character. A core holds the console from its first
 * character to the end of the line. Only once EL2's MMU is on (g_print_lock_on): exclusives need cacheable memory. A
 * core that waits 10 ms takes the console anyway, so one that stops mid-line can't silence the others. */
static unsigned g_print_lock, g_print_lock_on;
static int g_print_owner = -1;

static void print_own(void) {
    if (!g_print_lock_on) return;
    const int cpu = (int)cpu_index();
    if (__atomic_load_n(&g_print_owner, __ATOMIC_RELAXED) == cpu) return;
    uint64_t start, now;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(start));
    while (__atomic_exchange_n(&g_print_lock, 1u, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now));
        if (now - start > 240000u) break; /* 10 ms */
    }
    __atomic_store_n(&g_print_owner, cpu, __ATOMIC_RELAXED);
}

static void print_release(void) {
    if (!g_print_lock_on) return;
    __atomic_store_n(&g_print_owner, -1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_print_lock, 0u, __ATOMIC_RELEASE);
}

static void uart_putc(char c) {
    print_own();
    if (c == '\n') {
        uart_putc_raw(c);
        print_release();
        return;
    }
    uart_putc_raw(c);
}

static void uart_putc_raw(char c) {
#ifndef PI4_EL2_QEMU /* QEMU's PL011 resets with UARTEN clear and sends anyway */
    if ((rd32(PI4_UART_BASE + 0x30) & 0x101u) != 0x101u) return;
#endif
    for (uint32_t n = 0; (rd32(PI4_UART_BASE + 0x18) & (1u << 5)) && n < 2000000u; ++n) {}
    wr32(PI4_UART_BASE, (uint32_t)(unsigned char)c);
}

static void uart_puts(const char *s) {
    for (; *s; s++) {
        if (*s == '\n') uart_putc('\r');
        uart_putc(*s);
    }
}

static void uart_flush(void) {
    for (uint32_t n = 0; (rd32(PI4_UART_BASE + 0x18) & (1u << 3)) && n < 2000000u; ++n) {} /* FR.BUSY */
}

static void uart_hex(uint64_t v);
void uart_puts_raw(const char *s) { uart_puts(s); }
void uart_hex_raw(uint64_t v) { uart_hex(v); }
Pi4Stats pi4_stats;

static void uart_hex(uint64_t v) {
    uart_puts("0x");
    int started = 0;
    for (int i = 60; i >= 0; i -= 4) {
        unsigned d = (v >> i) & 15;
        if (d || started || i == 0) {
            uart_putc("0123456789abcdef"[d]);
            started = 1;
        }
    }
}

/* The power manager's watchdog: resets the whole chip when its 20-bit countdown (65536 ticks a second) reaches 0.
 * Same block and numbers as the BCM2712's; drivers/bcm2712/watchdog_bcm2712.hpp names their sources. */
/* PI4_RUN_SECONDS (board tests): after that long the watchdog isn't fed any more, so the board restarts into its
 * normal system by itself within 15 s, wherever the kernel is. 0, the default, feeds it for good. */
#ifndef PI4_RUN_SECONDS
#define PI4_RUN_SECONDS 0
#endif
static void watchdog_set(uint32_t ticks) {
#ifdef PI4_EL2_QEMU
    (void)ticks; /* QEMU's power manager resets at once */
#else
    if (PI4_RUN_SECONDS) {
        static uint64_t start, announced;
        const uint64_t now = SYSREG(cntpct_el0);
        if (!start) start = now;
        if (now - start > 24000000ULL * PI4_RUN_SECONDS) {
            if (!announced) {
                announced = 1;
                uart_puts("\n[PI4-EL2] test time is up: the board restarts within 15 s\n");
            }
            return;
        }
    }
    wr32(PI4_PM_BASE + PM_WDOG, PM_PASSWORD | (ticks & 0xfffffu));
    uint32_t rstc = rd32(PI4_PM_BASE + PM_RSTC);
    wr32(PI4_PM_BASE + PM_RSTC, PM_PASSWORD | (rstc & 0x00ffffffu & ~0x30u) | PM_FULL_RESET);
#endif
}

static _Noreturn void system_reset(void) {
    uart_flush();
#ifdef PI4_EL2_QEMU
    uart_puts("[PI4-EL2] QEMU build: no reset, parking\n");
#else
    watchdog_set(10u); /* about 150 us */
#endif
    for (;;) __asm__ volatile("wfe");
}

static inline uint64_t current_cpu(void) { return SYSREG(mpidr_el1) & 0xffULL; }

static uint32_t g_hvc_logs, g_sysreg_logs;
static uint64_t g_alive;

static void el2_setup_cpu(uint64_t cpu) {
    uint64_t midr = SYSREG(midr_el1);
    /* EL1 is AArch64 with stage 2 on. The shadow MMU traps its translation registers (TVM), TLB maintenance (TTLB)
     * and ID registers (TID3, to offer 16 KiB pages); SMC and IMPLEMENTATION DEFINED registers trap too. DC makes
     * the guest's accesses cacheable until it turns its MMU on, so EL2's cacheable view of its page tables stays
     * current; the shadow MMU clears it then. WFI and WFE are not trapped: EL1 takes the GIC-400's interrupts
     * itself (IMO = 0), the Pi 3's software interrupt controller isn't needed. */
    /* SWIO: the guest's DC ISW cleans as well, so it can't drop lines EL2 or the guest still needs. */
    /* TWI: an idle kernel waits in WFI without any other trap, and the watchdog, fed by traps, restarted a healthy
     * kernel on the board after 15 quiet seconds. A trapped WFI feeds it and waits here instead (el2_handle_sync). */
    /* TWE: WFE returns at once, as in QEMU. XNU's serial output waits for the PL011 in a WFE loop with interrupts
     * masked (serial_init+0xa8c); on the board that WFE slept for good once the transmit FIFO was full, and the event
     * stream below didn't wake it. With WFE trapped the loop polls and the kernel goes on. */
    uint64_t hcr = HCR_RW | HCR_VM | HCR_SWIO | HCR_TVM | HCR_TTLB | HCR_TID3 | HCR_TIDCP | HCR_TSC | HCR_DC | HCR_TWI |
                   HCR_TWE;
    __asm__ volatile("msr hcr_el2, %0" ::"r"(hcr));
    /* EL1 may use the physical counter and timer (bits 0, 1). And an event stream (EVNTEN, bit 2) from bit 9 of the
     * counter (EVNTI, bits 7:4): a wake-up event every 1,024 ticks, 43 us at 24 MHz. XNU's serial code waits for the
     * PL011's transmit FIFO in a WFE loop with interrupts masked; on the board nothing else woke it once the FIFO was
     * full (seen at serial_init+0xa8c, 2.8 s into the boot). QEMU's WFE returns at once and never showed it. */
    __asm__ volatile("msr cnthctl_el2, %0" ::"r"(3ULL | (1ULL << 2) | (9ULL << 4)));
    __asm__ volatile("msr cntvoff_el2, %0" ::"r"(0ULL));
    __asm__ volatile("msr cptr_el2, %0" ::"r"(0x33ffULL)); /* no FP/SIMD traps */
    /* Reset leaves these unknown and the OS lock on, which would mask the software steps the shadow MMU uses. */
    /* PMU: counters 0-1 are the guest's (HPMN = 2); EL2 keeps 2-5 for the census (HPME enables them whatever the
     * guest does with PMCR): cycles at EL1, at EL0, at EL2, and undefined-instruction exceptions (A72 event 0x81). */
    __asm__ volatile("msr mdcr_el2, %0" ::"r"(2ULL | (1ULL << 7)));
    __asm__ volatile("msr pmevtyper2_el0, %0\nmsr pmevtyper3_el0, %1\nmsr pmevtyper4_el0, %2\nmsr pmevtyper5_el0, %3"
                     ::"r"((1ULL << 30) | 0x11ULL), "r"((1ULL << 31) | 0x11ULL),
                     "r"((1ULL << 31) | (1ULL << 30) | (1ULL << 27) | 0x11ULL), "r"((1ULL << 27) | 0x81ULL));
    __asm__ volatile("msr pmcntenset_el0, %0\nisb" ::"r"(0x3cULL));
    __asm__ volatile("msr hstr_el2, xzr\nmsr mdscr_el1, xzr\nmsr oslar_el1, xzr");
    __asm__ volatile("msr vpidr_el2, %0" ::"r"(midr));
    __asm__ volatile("msr vmpidr_el2, %0" ::"r"(0x80000000ULL | cpu));

    /* GIC-400, as the Pi 5's stub sets it: this core's SGIs 0-15 and PPI 27 (the virtual timer) on, the CPU interface
     * on with every priority let through. Group and secure state are the firmware's (GICD_IGROUPR is RAZ/WI from the
     * non-secure side). */
    if (cpu == 0) wr32(PI4_GICD_BASE + 0x000, 3u);
    wr32(PI4_GICD_BASE + 0x080, 0xffffffffu);
    for (uint32_t i = 0; i < 8u; ++i) wr32(PI4_GICD_BASE + 0x400 + 4u * i, 0u);
    wr32(PI4_GICD_BASE + 0x100, 0x0800ffffu);
    wr32(PI4_GICC_BASE + 0x008, 3u);
    wr32(PI4_GICC_BASE + 0x004, 0xffu);
    wr32(PI4_GICC_BASE + 0x000, (rd32(PI4_GICC_BASE + 0x000) & 0x60u) | 7u);
    __asm__ volatile("dsb sy\nisb" ::: "memory");

    __asm__ volatile("msr sctlr_el1, %0" ::"r"(0x30d00800ULL)); /* MMU and caches off */
    __asm__ volatile("msr cpacr_el1, %0" ::"r"(3ULL << 20));
    __asm__ volatile("isb");
}

void el2_handle_unhandled(TrapFrame *tf) {
    uart_puts("\n[PI4-EL2] UNHANDLED ESR=");
    uart_hex(SYSREG(esr_el2));
    uart_puts(" ELR=");
    uart_hex(tf->elr);
    uart_puts(" FAR=");
    uart_hex(SYSREG(far_el2));
    uart_puts(" SPSR=");
    uart_hex(tf->spsr);
    uart_puts("\n");
}

/* Stall monitor (diagnostics). CPU 0 notes every trap here; CPU 1, woken from the firmware's spin table into
 * el2_secondary_main, watches it with its MMU off and prints what CPU 0 last did if the traps stop for 2 s. So the
 * line is in its own cache line, cleaned to memory after each change. */
struct stall_monitor {
    uint64_t traps, esr, elr, far, spsr, lr, in_el2, started;
} __attribute__((aligned(64)));
static struct stall_monitor g_mon;

static inline void mon_clean(void) {
    __asm__ volatile("dc civac, %0\ndsb sy" ::"r"(&g_mon) : "memory");
}

/* Trap census (speed work): per core, how many traps of each kind and how long EL2 took for them, and the system
 * registers behind the MSR/MRS traps. CPU 0's heartbeat prints the sum. */
enum { T_SYS, T_S2_PT, T_S2_GICC, T_S2_UART, T_S2_OTHER, T_HVC_PT, T_HVC, T_WFE, T_WFI, T_OTHER, T_KINDS };
static const char *const g_kind_names[T_KINDS] = {"sys", "s2pt", "s2gicc", "s2uart", "s2other", "hvcpt", "hvc", "wfe",
                                                  "wfi(idle)", "other"};
#define CENSUS_SYS_SLOTS 24u
struct cpu_census {
    uint64_t enter;
    uint32_t kind, sys_key;
    uint64_t n[T_KINDS], ticks[T_KINDS];
    uint32_t pmu_last[4];
    uint64_t pmu[4]; /* cycles EL1, EL0, EL2, undefined-instruction exceptions */
    struct {
        uint32_t key, used;
        uint64_t n, ticks;
    } sys[CENSUS_SYS_SLOTS];
} __attribute__((aligned(64)));
static struct cpu_census g_census[PI4_CPUS];
#define CENSUS(k) (g_census[cpu_index()].kind = (k))

static void census_enter(uint32_t ec, uint32_t iss, const TrapFrame *tf) {
    struct cpu_census *c = &g_census[cpu_index()];
    c->enter = SYSREG(cntpct_el0);
    c->sys_key = 0;
    if (ec == 0x18u) {
        c->kind = T_SYS;
        c->sys_key = (iss & ~(0x1fu << 5)) | 0x80000000u; /* without Rt */
    } else if (ec == 0x24u) {
        c->kind = T_S2_OTHER;
    } else if (ec == 0x16u || ec == 0x17u) {
        c->kind = tf->x[0] == MALUM_HVC_PT_ATOMIC ? T_HVC_PT : T_HVC;
    } else if (ec == 0x01u) {
        c->kind = (iss & 1u) ? T_WFE : T_WFI;
    } else {
        c->kind = T_OTHER;
    }
}

static void census_exit(void) {
    struct cpu_census *c = &g_census[cpu_index()];
    const uint64_t dt = SYSREG(cntpct_el0) - c->enter;
    uint32_t now[4];
    __asm__ volatile("mrs %0, pmevcntr2_el0\nmrs %1, pmevcntr3_el0\nmrs %2, pmevcntr4_el0\nmrs %3, pmevcntr5_el0"
                     : "=r"(now[0]), "=r"(now[1]), "=r"(now[2]), "=r"(now[3]));
    for (int i = 0; i < 4; ++i) {
        c->pmu[i] += (uint32_t)(now[i] - c->pmu_last[i]);
        c->pmu_last[i] = now[i];
    }
    c->n[c->kind]++;
    c->ticks[c->kind] += dt;
    if (c->sys_key) {
        for (uint32_t i = 0; i < CENSUS_SYS_SLOTS; ++i) {
            if (c->sys[i].used && c->sys[i].key != c->sys_key) continue;
            c->sys[i].used = 1;
            c->sys[i].key = c->sys_key;
            c->sys[i].n++;
            c->sys[i].ticks += dt;
            break;
        }
    }
}

/* Sampled kernel sites of emulated instructions (HVC 0x77770024 from v8_0_lse_el1.c). */
#define SITE_SLOTS 1024u
static struct {
    uint64_t pc, n;
} g_sites[SITE_SLOTS];
static uint64_t g_sites_dropped;
static unsigned g_sites_lock;

static void sites_print(void) {
    uart_puts("[PI4-CENSUS] emulated kernel sites (pc:samples), top 64 of ");
    uint32_t used = 0;
    while (used < SITE_SLOTS && g_sites[used].n) ++used;
    uart_hex(used);
    uart_puts(", dropped ");
    uart_hex(g_sites_dropped);
    uart_puts(":");
    uint64_t shown[SITE_SLOTS / 64u];
    for (uint32_t i = 0; i < SITE_SLOTS / 64u; ++i) shown[i] = 0;
    for (uint32_t k = 0; k < 64u; ++k) {
        uint32_t best = SITE_SLOTS;
        for (uint32_t i = 0; i < used; ++i)
            if (!(shown[i / 64u] >> (i % 64u) & 1u) && (best == SITE_SLOTS || g_sites[i].n > g_sites[best].n)) best = i;
        if (best == SITE_SLOTS) break;
        shown[best / 64u] |= 1ULL << (best % 64u);
        uart_puts(" ");
        uart_hex(g_sites[best].pc);
        uart_puts(":");
        uart_hex(g_sites[best].n);
    }
    uart_puts("\n");
}

static void census_print(void) {
    uart_puts("[PI4-CENSUS] kind:count/ms");
    for (uint32_t k = 0; k < T_KINDS; ++k) {
        uint64_t n = 0, ticks = 0;
        for (uint32_t c = 0; c < PI4_CPUS; ++c) {
            n += g_census[c].n[k];
            ticks += g_census[c].ticks[k];
        }
        uart_puts(" ");
        uart_puts(g_kind_names[k]);
        uart_puts(":");
        uart_hex(n);
        uart_puts("/");
        uart_hex(ticks / 24000u);
    }
    {
        uint64_t p[4] = {0, 0, 0, 0};
        for (uint32_t c = 0; c < PI4_CPUS; ++c)
            for (int i = 0; i < 4; ++i) p[i] += g_census[c].pmu[i];
        uart_puts("\n[PI4-CENSUS] pmu Mcycles el1 ");
        uart_hex(p[0] >> 20);
        uart_puts(" el0 ");
        uart_hex(p[1] >> 20);
        uart_puts(" el2 ");
        uart_hex(p[2] >> 20);
        uart_puts(" undef-exceptions ");
        uart_hex(p[3]);
    }
    uart_puts("\n[PI4-CENSUS] sysreg (op0 op1 CRn CRm op2, dir 1=read):count/ms");
    for (uint32_t i = 0; i < CENSUS_SYS_SLOTS; ++i) {
        const uint32_t key = g_census[0].sys[i].key;
        if (!g_census[0].sys[i].used) break;
        uint64_t n = 0, ticks = 0;
        for (uint32_t c = 0; c < PI4_CPUS; ++c)
            for (uint32_t j = 0; j < CENSUS_SYS_SLOTS; ++j)
                if (g_census[c].sys[j].used && g_census[c].sys[j].key == key) {
                    n += g_census[c].sys[j].n;
                    ticks += g_census[c].sys[j].ticks;
                }
        uart_puts(" ");
        uart_hex((key >> 20) & 3u);
        uart_puts(",");
        uart_hex((key >> 14) & 7u);
        uart_puts(",");
        uart_hex((key >> 10) & 15u);
        uart_puts(",");
        uart_hex((key >> 1) & 15u);
        uart_puts(",");
        uart_hex((key >> 17) & 7u);
        uart_puts(key & 1u ? "r:" : "w:");
        uart_hex(n);
        uart_puts("/");
        uart_hex(ticks / 24000u);
    }
    uart_puts("\n");
}

void el2_sync_exit(void) {
    census_exit();
    g_mon.in_el2 = 0;
    mon_clean();
}

void el2_handle_irq(TrapFrame *tf) {
    /* With IMO = 0 no physical IRQ is routed here. */
    el2_handle_unhandled(tf);
    for (;;) __asm__ volatile("wfe");
}

extern _Noreturn void enter_el1(uint64_t entry, uint64_t x0);

#if PI4_CPUS > 1
/* PSCI for CPUs 1-3. CPU_ON wakes a core from the firmware's spin table (armstub8: CPU n waits for an address at
 * 0xd8 + 8 n) into _start, which gives it its own EL2 stack and el2_secondary_main: shadow MMU and EL2 set up like
 * CPU 0's, then XNU's entry at EL1 with the context in x0. A core XNU turns off waits in EL2 for the next CPU_ON. From
 * Pumila's Pi 3 port (github.com/msfbeast/pumila, malum-xlate/pi3/malum_el2_pi3.c at 065b68e, MIT). */
enum { CPU_OFFLINE, CPU_STARTING, CPU_ONLINE };
static struct {
    uint64_t entry, context;
    unsigned state, in_el2;
} __attribute__((aligned(64))) g_handoff[PI4_CPUS];

static int64_t psci_cpu_on(uint64_t mpidr, uint64_t entry, uint64_t context) {
    const uint64_t id = mpidr & 0xffULL;
    uart_puts("[PI4-SMP] CPU_ON ");
    uart_hex(mpidr);
    uart_puts(" entry ");
    uart_hex(entry);
    uart_puts("\n");
    if (id >= PI4_CPUS || (mpidr & 0xffffff00ULL)) return -2; /* INVALID_PARAMETERS */
    if (id == 0) return -4;                                    /* ALREADY_ON */
    if (entry < 0x40000000ULL || entry >= 0xFC000000ULL || (entry & 3u)) return -9; /* INVALID_ADDRESS */
    unsigned expected = CPU_OFFLINE;
    if (!__atomic_compare_exchange_n(&g_handoff[id].state, &expected, CPU_STARTING, 0, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE))
        return expected == CPU_ONLINE ? -4 : -5; /* ALREADY_ON, ON_PENDING */
    g_handoff[id].context = context;
    __atomic_store_n(&g_handoff[id].entry, entry, __ATOMIC_RELEASE);
    /* The core reads its spin-table slot with its MMU off, from memory. A core that XNU turned off waits in EL2
     * (psci_cpu_off) with its MMU on and sees the entry through the cache; SEV wakes either. */
    __asm__ volatile("dc civac, %0\ndsb sy" ::"r"(&g_handoff[id]) : "memory");
    if (!__atomic_load_n(&g_handoff[id].in_el2, __ATOMIC_ACQUIRE))
        __asm__ volatile("str %0, [%1]\ndc civac, %1\ndsb sy" ::"r"(0x80000ULL), "r"(0xd8UL + 8u * id) : "memory");
    __asm__ volatile("sev");
    return 0;
}

static _Noreturn void secondary_enter(uint64_t cpu) {
    uint64_t entry;
    while (!(entry = __atomic_load_n(&g_handoff[cpu].entry, __ATOMIC_ACQUIRE))) __asm__ volatile("wfe");
    const uint64_t context = g_handoff[cpu].context;
    __atomic_store_n(&g_handoff[cpu].state, CPU_ONLINE, __ATOMIC_RELEASE);
    uart_puts("[PI4-SMP] cpu ");
    uart_hex(cpu);
    uart_puts(" enters XNU at ");
    uart_hex(entry);
    uart_puts("\n");
    el2_setup_cpu(cpu);
    enter_el1(entry, context);
}

/* CPU_OFF from a secondary: forget its entry, wait for the next CPU_ON. */
static void psci_cpu_off(TrapFrame *tf) {
    const unsigned cpu = cpu_index();
    (void)tf;
    if (cpu == 0) return;
    __atomic_store_n(&g_handoff[cpu].entry, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_handoff[cpu].state, CPU_OFFLINE, __ATOMIC_RELEASE);
    secondary_enter(cpu);
}
#endif

static void handle_call(TrapFrame *tf) {
    const uint64_t fid = tf->x[0];
    /* A guest that still makes calls is alive: a test start's watchdog gets its 15 s again. */
    watchdog_set(15u << 16);
    switch (fid) {
    case PI4_HVC_SHADOW_STATS:
        tf->x[0] = 0ULL;
        tf->x[1] = pi4_stats.roots_built;
        tf->x[2] = pi4_stats.evictions;
        tf->x[3] = pi4_stats.root_loads;
        tf->x[4] = pi4_stats.shadow_bytes;
        tf->x[5] = pi4_stats.cpu[0].faults;
        break;
    case PSCI_VERSION:
        tf->x[0] = 0x00010001ULL; /* 1.1 */
        break;
    case PSCI_FEATURES:
        tf->x[0] = (tf->x[1] == PSCI_SYSTEM_RESET || tf->x[1] == PSCI_SYSTEM_OFF || tf->x[1] == PSCI_VERSION ||
                    tf->x[1] == PSCI_FEATURES ||
                    (PI4_CPUS > 1 && (tf->x[1] == PSCI_CPU_ON || tf->x[1] == PSCI_CPU_ON_32 ||
                                      tf->x[1] == PSCI_CPU_OFF || tf->x[1] == PSCI_AFFINITY_INFO)))
                       ? 0ULL
                       : PSCI_NOT_SUPPORTED;
        break;
#if PI4_CPUS > 1
    case PSCI_CPU_ON:
    case PSCI_CPU_ON_32:
        tf->x[0] = (uint64_t)psci_cpu_on(tf->x[1], tf->x[2], tf->x[3]);
        break;
    case PSCI_AFFINITY_INFO: {
        const uint64_t id = tf->x[1] & 0xffULL;
        if (id >= PI4_CPUS || (tf->x[1] & 0xffffff00ULL)) {
            tf->x[0] = (uint64_t)-2LL;
        } else {
            const unsigned st = id == 0 ? CPU_ONLINE : __atomic_load_n(&g_handoff[id].state, __ATOMIC_ACQUIRE);
            tf->x[0] = st == CPU_ONLINE ? 0ULL : st == CPU_STARTING ? 2ULL : 1ULL;
        }
        break;
    }
    case PSCI_CPU_OFF:
        psci_cpu_off(tf); /* returns only for CPU 0, which can't go */
        tf->x[0] = (uint64_t)-3LL;
        break;
#endif
        break;
    case PSCI_SYSTEM_RESET:
        uart_puts("[PI4-EL2] PSCI SYSTEM_RESET\n");
        system_reset();
    case PSCI_SYSTEM_OFF:
        /* The Pi can't switch itself off; stop all work and let the user remove power. */
        uart_puts("[PI4-EL2] PSCI SYSTEM_OFF: stopped, the board can be switched off\n");
        uart_flush();
        for (;;) __asm__ volatile("wfe");
    case MALUM_HVC_TIMER_RELAY_ACK:
    case 0x77770008ULL: /* the shim's SPI relay: interrupts reach EL1 directly here */
        tf->x[0] = 0ULL; /* there is no relay on this board yet */
        break;
    case 0x77770022ULL: /* "alive" from the EL1 emulation of LSE and crypto (v8_0_lse_el1.c): fed the watchdog */
        ++g_alive;
        tf->x[0] = 0ULL;
        break;
    case 0x77770020ULL: /* the shim's IRQ statistics: native mode, nothing relayed */
        tf->x[0] = 0ULL;
        tf->x[1] = tf->x[2] = tf->x[3] = 0ULL;
        break;
    case MALUM_HVC_BREADCRUMB:
        uart_puts("[BREADCRUMB] id=");
        uart_hex(tf->x[1]);
        uart_puts(" a0=");
        uart_hex(tf->x[2]);
        uart_puts(" a1=");
        uart_hex(tf->x[3]);
        uart_puts("\n");
        tf->x[0] = 0ULL;
        break;
    case 0x77770001ULL: /* the shim: a user instruction it can't emulate (the program gets SIGILL); first 16 */
    case 0x77770024ULL: { /* EL1 emulation: a sampled address of an emulated kernel instruction */
        const uint64_t pc = tf->x[1];
        smp_lock(&g_sites_lock);
        uint32_t i = 0;
        while (i < SITE_SLOTS && g_sites[i].n && g_sites[i].pc != pc) ++i;
        if (i < SITE_SLOTS) {
            g_sites[i].pc = pc;
            g_sites[i].n++;
        } else {
            g_sites_dropped++;
        }
        smp_unlock(&g_sites_lock);
        tf->x[0] = 0ULL;
        break;
    }
    case 0x77770023ULL: { /* the shim: a user instruction it can't handle; retry (0) unless the same one again (1) */
        static uint64_t stale, last_pc, last_w;
        const int again = tf->x[1] == last_pc && tf->x[2] == last_w;
        last_pc = tf->x[1];
        last_w = tf->x[2];
        if (!again) ++stale;
        if (again || stale <= 16u || !(stale & 255u)) {
            uart_puts(again ? "[PI4-EL2] user instruction trapped again, SIGILL: pc " : "[PI4-EL2] stale code retried #");
            if (!again) {
                uart_hex(stale);
                uart_puts(": pc ");
            }
            uart_hex(tf->x[1]);
            uart_puts(" insn ");
            uart_hex(tf->x[2]);
            uart_puts("\n");
        }
        tf->x[0] = again ? 1ULL : 0ULL;
        break;
    }
    case 0x77770002ULL: { /* the shim: a code page rewritten in place (Tier 1); first 12 */
        static uint32_t notes;
        if (notes++ < 32u) {
            uart_puts(fid == 0x77770001ULL ? "[PI4-EL2] user instruction not emulated: pc " : "[PI4-EL2] user page rewritten: pc ");
            uart_hex(tf->x[1]);
            uart_puts(fid == 0x77770001ULL ? " insn " : " first insn ");
            uart_hex(tf->x[2]);
            uart_puts(" x3 ");
            uart_hex(tf->x[3]);
            uart_puts("\n");
        }
        tf->x[0] = 0ULL;
        break;
    }
    default:
        if ((fid & 0xffff0000ULL) == 0xc1000000ULL) {
            /* Apple's own hypervisor calls of its virtual machine: the Pi 5's stub answers all of them with 0. */
            tf->x[0] = 0ULL;
            break;
        }
        if (g_hvc_logs < 8u) {
            g_hvc_logs++;
            uart_puts("[PI4-EL2] HVC/SMC fid=");
            uart_hex(fid);
            uart_puts(" @ ");
            uart_hex(tf->elr);
            uart_puts("\n");
        }
        tf->x[0] = PSCI_NOT_SUPPORTED;
        break;
    }
}

/* The faulting IPA of a stage-2 data abort, in HPFAR_EL2's format (IPA[47:12] in bits [39:4]). The architecture
 * keeps HPFAR_EL2 valid for stage-2 translation and access-flag faults, and for faults during a stage-1 table walk,
 * but not for a stage-2 permission fault on an ordinary access. The Cortex-A72 leaves it stale there (tried on the
 * board: the shadow MMU looked at the wrong page and the guest's store faulted forever), QEMU fills it in. So for
 * those, translate FAR through the guest's current stage 1 with AT S1E1R, keeping the guest's PAR_EL1. Returns 0 if
 * the address can't be found; the guest then retries the access. */
static uint64_t s2_fault_hpfar(uint64_t esr, uint64_t far) {
    const uint64_t dfsc = esr & 0x3f, s1ptw = (esr >> 7) & 1;
    if (s1ptw || (dfsc & 0x3c) != 0x0c) return SYSREG(hpfar_el2); /* not a permission fault, or during a walk */
    const uint64_t guest_par = SYSREG(par_el1);
    __asm__ volatile("at s1e1r, %0\nisb" ::"r"(far) : "memory");
    const uint64_t par = SYSREG(par_el1);
    __asm__ volatile("msr par_el1, %0" ::"r"(guest_par));
    if (par & 1) return 0;
    return (par & 0x0000fffffffff000ULL) >> 8;
}

/* Reads a 64-bit word at a guest virtual address (stage 1 by AT, stage 2 is the identity for RAM). 0 if unmapped. */
static int guest_read64(uint64_t va, uint64_t *out) {
    if (va & 7u) return 0;
    const uint64_t guest_par = SYSREG(par_el1);
    __asm__ volatile("at s1e1r, %0\nisb" ::"r"(va) : "memory");
    const uint64_t par = SYSREG(par_el1);
    __asm__ volatile("msr par_el1, %0" ::"r"(guest_par));
    if (par & 1) return 0;
    const uint64_t pa = (par & 0x0000fffffffff000ULL) | (va & 0xfffULL);
    if (pa < 0x40000000ULL || pa >= 0xFC000000ULL) return 0;
    *out = *(volatile uint64_t *)pa;
    return 1;
}

/* The guest's call stack from its frame pointers, for a log that says who called. */
static void guest_backtrace(const TrapFrame *tf) {
    uart_puts("[PI4-EL2] backtrace: pc ");
    uart_hex(tf->elr);
    uart_puts(" lr ");
    uart_hex(tf->x[30]);
    uint64_t fp = tf->x[29];
    for (int i = 0; i < 24 && fp; ++i) {
        uint64_t next, lr;
        if (!guest_read64(fp, &next) || !guest_read64(fp + 8, &lr)) break;
        uart_puts(" ");
        uart_hex(lr & 0x0000ffffffffffffULL ? (lr | 0xffff000000000000ULL) : lr);
        fp = next;
    }
    uart_puts("\n");
    uart_puts("[PI4-EL2] x0-x3 ");
    for (int i = 0; i < 4; ++i) { uart_hex(tf->x[i]); uart_puts(" "); }
    uart_puts("\n");
}

/* Heartbeat for board runs: counts of traps by kind, printed now and then, so a log shows whether the kernel idles
 * (WFI), works (stage-2 faults, system registers) or went quiet. */
static uint64_t g_traps, g_wfi, g_wfe, g_s2, g_sys, g_hvc;

static void heartbeat(void) {
    uart_puts("[PI4-EL2] traps ");
    uart_hex(g_traps);
    uart_puts(" wfi ");
    uart_hex(g_wfi);
    uart_puts(" wfe ");
    uart_hex(g_wfe);
    uart_puts(" s2 ");
    uart_hex(g_s2);
    uart_puts(" sys ");
    uart_hex(g_sys);
    uart_puts(" hvc ");
    uart_hex(g_hvc);
    uart_puts(" alive ");
    uart_hex(g_alive);
    uart_puts(" cntpct ");
    uart_hex(SYSREG(cntpct_el0));
    uart_puts(" clo ");
    uart_hex(rd32(0xFE003004UL)); /* the 1 MHz system timer, to measure the counter's rate against */
    uart_puts(" cntv_ctl ");
    uart_hex(SYSREG(cntv_ctl_el0));
    uart_puts(" isr ");
    uart_hex(SYSREG(isr_el1));
    uart_puts("\n");
}

/* The guest's accesses to the GIC CPU interface's first page, which stage 2 hides: done here on the real one. Each
 * interrupt the kernel acknowledges (a read of IAR, 0x0c) is counted, and every 64th prints where the kernel was when
 * it came: ELR_EL1, which the kernel's vector saved and hasn't changed yet. Returns 0 without a syndrome. */
static uint64_t g_irqs;

static int gicc_trap(TrapFrame *tf, uint64_t esr, uint64_t offset) {
    if (!((esr >> 24) & 1u)) return 0;
    const uint32_t srt = (uint32_t)((esr >> 16) & 31u), wnr = (uint32_t)((esr >> 6) & 1u);
    if (wnr) {
        wr32(PI4_GICC_BASE + offset, (uint32_t)(srt < 31u ? tf->x[srt] : 0u));
    } else {
        const uint32_t v = rd32(PI4_GICC_BASE + offset);
        if (srt < 31u) tf->x[srt] = v;
        if (offset == 0x0cu && (v & 0x3ffu) < 1020u && !(++g_irqs & 4095u)) {
            uart_puts("[PI4-EL2] irq ");
            uart_hex(g_irqs);
            uart_puts(" intid ");
            uart_hex(v & 0x3ffu);
            uart_puts(" interrupted at ");
            uart_hex(SYSREG(elr_el1));
            uart_puts(" spsr ");
            uart_hex(SYSREG(spsr_el1));
            uart_puts("\n");
        }
    }
    tf->elr += 4;
    return 1;
}

/* The guest's accesses to the PL011: stage 2 has its page read-only, so writes come here (reads too with
 * PI4_TRAP_UART, which reports long polls). Returns 0 if the access has no syndrome. */
static int uart_write_trap(TrapFrame *tf, uint64_t esr, uint64_t offset) {
    static uint32_t logs __attribute__((unused));
    if (!((esr >> 24) & 1u)) return 0; /* need ISV */
    const uint32_t srt = (uint32_t)((esr >> 16) & 31u);
    if (!((esr >> 6) & 1u)) { /* a read (with PI4_TRAP_UART the page has no access at all) */
        static uint64_t last_elr, same;
        const uint32_t v = rd32(PI4_UART_BASE + offset);
        if (srt < 31u) tf->x[srt] = v;
        same = tf->elr == last_elr ? same + 1 : 0;
        last_elr = tf->elr;
        if (same == (1u << 20) || same == (1u << 22)) {
            uart_puts("[PI4-EL2] guest polls PL011 +");
            uart_hex(offset);
            uart_puts(" at ");
            uart_hex(tf->elr);
            uart_puts(": FR ");
            uart_hex(rd32(PI4_UART_BASE + 0x18));
            uart_puts(" CR ");
            uart_hex(rd32(PI4_UART_BASE + 0x30));
            uart_puts(" LCRH ");
            uart_hex(rd32(PI4_UART_BASE + 0x2c));
            uart_puts(" IBRD ");
            uart_hex(rd32(PI4_UART_BASE + 0x24));
            uart_puts(" FBRD ");
            uart_hex(rd32(PI4_UART_BASE + 0x28));
            uart_puts(" RIS ");
            uart_hex(rd32(PI4_UART_BASE + 0x3c));
            uart_puts(" DMACR ");
            uart_hex(rd32(PI4_UART_BASE + 0x48));
            /* does it drain at all, and how fast? counter ticks until TXFF clears, then until the FIFO is empty */
            const uint64_t t0 = SYSREG(cntpct_el0);
            uint64_t t1 = 0, t2 = 0;
            while (SYSREG(cntpct_el0) - t0 < 54000000ULL * 3) {
                const uint32_t fr = rd32(PI4_UART_BASE + 0x18);
                if (!t1 && !(fr & (1u << 5))) t1 = SYSREG(cntpct_el0) - t0;
                if (!t2 && (fr & (1u << 7))) { t2 = SYSREG(cntpct_el0) - t0; break; }
            }
            uart_puts(" notfull@");
            uart_hex(t1);
            uart_puts(" empty@");
            uart_hex(t2);
            uart_puts(" CM_UARTCTL ");
            uart_hex(rd32(0xFE1010F0UL));
            uart_puts(" DIV ");
            uart_hex(rd32(0xFE1010F4UL));
            uart_puts(" GPFSEL1 ");
            uart_hex(rd32(0xFE200004UL));
            uart_puts(" PUPPDN0 ");
            uart_hex(rd32(0xFE2000E4UL));
            uart_puts("\n");
            guest_backtrace(tf);
        }
        tf->elr += 4;
        return 1;
    }
    uint32_t value = (uint32_t)(srt < 31u ? tf->x[srt] : 0u);
    tf->elr += 4;
    /* XNU sets the PL011 up a second time during boot: UART off (CR 0x300), LCRH, UART on (CR 0x301). On the board a
     * PL011 switched off while it still has characters to send stopped sending for good: FR stayed TXFF | BUSY and
     * the kernel waited for room forever (2026-12-31). The firmware has already set it up (115200 8N1, FIFOs on), so
     * its configuration registers keep that: CR, LCRH, IBRD, FBRD, IFLS and DMACR writes are dropped. Data and the
     * interrupt mask/clear pass through. */
    if (offset == 0x24u || offset == 0x28u || offset == 0x2cu || offset == 0x30u || offset == 0x34u ||
        offset == 0x48u) {
#ifdef PI4_TRAP_UART
        if (logs < 24u) {
            ++logs;
            uart_puts("[PI4-EL2] guest PL011 write dropped +");
            uart_hex(offset);
            uart_puts(" = ");
            uart_hex(value);
            uart_puts("\n");
        }
#endif
        return 1;
    }
    wr32(PI4_UART_BASE + offset, value);
    return 1;
}

void el2_handle_sync(TrapFrame *tf) {
    /* The guest still traps here, so it is running: the watchdog gets its 15 s again. A kernel that hangs, or waits
     * without trapping, has the board restart into its normal system. */
    watchdog_set(15u << 16);
    const uint64_t esr = SYSREG(esr_el2);
    const uint32_t ec = (uint32_t)((esr >> 26) & 0x3f);
    const uint32_t iss = (uint32_t)(esr & 0x1ffffff);

    ++g_traps;
    census_enter(ec, iss, tf);
    g_mon.traps = g_traps;
    g_mon.esr = esr;
    g_mon.elr = tf->elr;
    g_mon.far = SYSREG(far_el2);
    g_mon.spsr = tf->spsr;
    g_mon.lr = tf->x[30];
    g_mon.in_el2 = 1;
    mon_clean();
    if (ec == 0x01u && (iss & 1u)) ++g_wfe;
    else if (ec == 0x01u) ++g_wfi;
    else if (ec == 0x24u) ++g_s2;
    else if (ec == 0x18u) ++g_sys;
    else if (ec == 0x16u || ec == 0x17u) ++g_hvc;
    if (cpu_index() == 0) { /* only CPU 0 prints these, so they don't interleave */
        static uint64_t cpu0_traps;
        if (!(++cpu0_traps & 0x7ffffu)) {
            heartbeat();
            census_print();
            sites_print();
        }
    }
    if (ec == 0x01u && (iss & 1u)) { /* WFE: a spurious wake is allowed (see el2_setup_cpu) */
#ifdef PI4_TRAP_WFE /* diagnostics: report where every 4,096th one waits */
        static uint64_t wfe;
        if (!(++wfe & 4095u)) {
            uart_puts("[PI4-EL2] WFE ");
            uart_hex(wfe);
            uart_puts(" at ");
            uart_hex(tf->elr);
            uart_puts(" lr ");
            uart_hex(tf->x[30]);
            uart_puts(" PL011 FR ");
            uart_hex(rd32(PI4_UART_BASE + 0x18));
            uart_puts(" CR ");
            uart_hex(rd32(PI4_UART_BASE + 0x30));
            uart_puts(" LCRH ");
            uart_hex(rd32(PI4_UART_BASE + 0x2c));
            uart_puts(" IMSC ");
            uart_hex(rd32(PI4_UART_BASE + 0x38));
            uart_puts(" IBRD ");
            uart_hex(rd32(PI4_UART_BASE + 0x24));
            uart_puts("\n");
            if (wfe == 4096u) { /* once: the serial driver's structure that the loop walks (x21) */
                uart_puts("[PI4-EL2] x19 ");
                uart_hex(tf->x[19]);
                uart_puts(" x21 ");
                uart_hex(tf->x[21]);
                const uint64_t saved = SYSREG(par_el1);
                __asm__ volatile("at s1e1r, %0\nisb" ::"r"(tf->x[21]) : "memory");
                const uint64_t par = SYSREG(par_el1);
                __asm__ volatile("msr par_el1, %0" ::"r"(saved));
                if (!(par & 1)) {
                    const volatile uint64_t *q = (const volatile uint64_t *)((par & 0x0000fffffffff000ULL) | (tf->x[21] & 0xfffULL));
                    for (uint32_t i = 0; i < 10u; ++i) {
                        uart_puts(" ");
                        uart_hex(q[i]);
                    }
                }
                uart_puts("\n");
            }
        }
#endif
        tf->elr += 4;
        return;
    }
    if (ec == 0x01u && !(iss & 1u)) {
        /* WFI: the kernel idles until an interrupt. XNU can idle for half a minute when nothing is due (its timer
         * was set 26 s ahead on the board), longer than the watchdog's 15 s. So EL2 waits here instead, feeding it:
         * WFE, woken by the counter's event stream (el2_setup_cpu), until the GIC has an interrupt pending for this
         * CPU (GICC_HPPIR, which has no side effects). EL1 takes it as soon as we return past its WFI. A WFI at EL2
         * isn't used: it doesn't wake for an interrupt routed to EL1. */
        uint64_t fed = SYSREG(cntpct_el0);
        while ((rd32(PI4_GICC_BASE + 0x18) & 0x3ffu) == 0x3ffu) {
            __asm__ volatile("wfe");
            const uint64_t now = SYSREG(cntpct_el0);
            if (now - fed > 24000000ULL) {
                watchdog_set(15u << 16);
                fed = now;
            }
        }
        tf->elr += 4;
        return;
    }
    if (ec == 0x24u) {
        const uint64_t far = SYSREG(far_el2), hpfar = s2_fault_hpfar(esr, far);
        /* A guest stuck on one access shows itself once, instead of a silent hang. */
        static uint64_t last_elr, repeats;
        repeats = tf->elr == last_elr ? repeats + 1 : 0;
        last_elr = tf->elr;
        if (repeats == 1000) {
            uart_puts("[PI4-EL2] stage-2 fault repeats: ESR=");
            uart_hex(esr);
            uart_puts(" FAR=");
            uart_hex(far);
            uart_puts(" HPFAR=");
            uart_hex(SYSREG(hpfar_el2));
            uart_puts(" resolved=");
            uart_hex(hpfar);
            uart_puts(" ELR=");
            uart_hex(tf->elr);
            uart_puts("\n");
        }
        if (hpfar == 0) return; /* address unknown: let the guest retry */
        CENSUS(T_S2_PT);
        if (shadow_mmu_handle_s2_dabt(tf, esr, far, hpfar)) return;
        CENSUS(T_S2_OTHER);
        /* AppleVirtualPlatformARMPE probes paravirtual registers at hard-coded addresses in [0x00400000, 0x00500000),
         * which stage 2 hides here (the stub's own memory): reads give 0, writes are dropped. As Pumila's Pi 3 stub. */
        const uint64_t ipa = ((hpfar >> 4) << 12) | (far & 0xfffULL);
        if ((ipa & ~0xfffULL) == PI4_GICC_PA) CENSUS(T_S2_GICC);
        if ((ipa & ~0xfffULL) == PI4_GICC_PA && gicc_trap(tf, esr, ipa & 0xfffULL)) return;
        if ((ipa & ~0xfffULL) == PI4_UART_PA) CENSUS(T_S2_UART);
        if ((ipa & ~0xfffULL) == PI4_UART_PA && uart_write_trap(tf, esr, ipa & 0xfffULL)) return;
        if (ipa >= 0x00400000ULL && ipa < 0x00500000ULL) {
            /* Without a syndrome (ISV = 0, e.g. a load pair) the destination keeps its value, as on the Pi 3. */
            const uint32_t isv = (uint32_t)((esr >> 24) & 1u);
            const uint32_t srt = (uint32_t)((esr >> 16) & 31u), wnr = (uint32_t)((esr >> 6) & 1u);
            if (isv && !wnr && srt < 31u) tf->x[srt] = 0ULL;
            tf->elr += 4;
            return;
        }
        uart_puts("[PI4-EL2] stage-2 fault at IPA ");
        uart_hex(ipa);
        uart_puts("\n");
    }
    if (ec == 0x32u && shadow_mmu_handle_step(tf)) return;
    if (ec == 0x16u && (iss & 0xffffu)) { /* diagnostics: "hvc #n" patched over a function's first word (a NOP here) */
        static uint32_t traces;
        if (traces++ < 200u) {
            uart_puts("[PI4-TRACE] #");
            uart_hex(iss & 0xffffu);
            uart_puts(" cpu ");
            uart_hex(cpu_index());
            uart_puts(" lr ");
            uart_hex(tf->x[30]);
            uart_puts(" x0 ");
            uart_hex(tf->x[0]);
            uart_puts(" x1 ");
            uart_hex(tf->x[1]);
            uart_puts(" x2 ");
            uart_hex(tf->x[2]);
            uart_puts("\n");
        }
        return; /* ELR is past the HVC already */
    }
    if (ec == 0x16u || ec == 0x17u) { /* HVC, SMC */
        if (tf->x[0] == MALUM_HVC_PT_ATOMIC) {
            shadow_mmu_lse_hvc(tf);
        } else if (tf->x[0] == MALUM_HVC_REFETCH && shadow_mmu_record_refetch(tf->x[1], tf->x[2], tf->x[3])) {
            tf->x[0] = 0ULL;
        } else {
            handle_call(tf);
        }
        if (ec == 0x17u) tf->elr += 4; /* an SMC's ELR points at the SMC itself */
        return;
    }
    if (ec == 0x18u && shadow_mmu_handle_sysreg(tf, iss)) return;
    if (ec == 0x18u) { /* other trapped MSR/MRS (IMPLEMENTATION DEFINED): reads give 0, writes are dropped */
        const uint32_t is_read = iss & 1u, rt = (iss >> 5) & 31u;
        if (g_sysreg_logs < 24u) {
            g_sysreg_logs++;
            uart_puts(is_read ? "[PI4-EL2] MRS " : "[PI4-EL2] MSR ");
            uart_hex(iss);
            uart_puts(" @ ");
            uart_hex(tf->elr);
            uart_puts("\n");
        }
        if (is_read && rt < 31u) tf->x[rt] = 0;
        tf->elr += 4;
        return;
    }
    el2_handle_unhandled(tf);
    for (;;) __asm__ volatile("wfe");
}

/* CPU 1, MMU and caches off: reads of g_mon go to memory, where CPU 0 cleans it. */
static uint64_t mon_read(const volatile uint64_t *p) { return *p; }

void el2_secondary_main(uint64_t cpu) {
#if PI4_CPUS > 1
    if (cpu < PI4_CPUS) {
        shadow_mmu_init_cpu(); /* EL2's MMU and stage 2 on this core: the tables are CPU 0's */
        __atomic_store_n(&g_handoff[cpu].in_el2, 1u, __ATOMIC_RELEASE);
        secondary_enter(cpu);
    }
    for (;;) __asm__ volatile("wfe");
#endif
    if (cpu != 1u) for (;;) __asm__ volatile("wfe");
    uart_puts("[PI4-EL2] cpu1: stall monitor running\n");
    uint64_t last = ~0ULL, since = SYSREG(cntpct_el0), reported = 0;
    for (;;) {
        const uint64_t traps = mon_read(&g_mon.traps), now = SYSREG(cntpct_el0);
        if (traps != last) {
            last = traps;
            since = now;
            reported = 0;
            continue;
        }
        if (reported || !mon_read(&g_mon.started) || now - since < 24000000ULL * 2) continue;
        if (mon_read(&g_mon.in_el2) && ((mon_read(&g_mon.esr) >> 26) & 0x3fu) == 0x01u) continue; /* idling */
        reported = 1;
        uart_puts("\n[PI4-EL2] cpu1: no trap from cpu0 for 2 s. Last trap #");
        uart_hex(traps);
        uart_puts(mon_read(&g_mon.in_el2) ? ", cpu0 still IN EL2 handling it" : ", cpu0 back in EL1");
        uart_puts(": ESR ");
        uart_hex(mon_read(&g_mon.esr));
        uart_puts(" ELR ");
        uart_hex(mon_read(&g_mon.elr));
        uart_puts(" FAR ");
        uart_hex(mon_read(&g_mon.far));
        uart_puts(" SPSR ");
        uart_hex(mon_read(&g_mon.spsr));
        uart_puts(" LR ");
        uart_hex(mon_read(&g_mon.lr));
        uart_puts("\n[PI4-EL2] cpu1: GICD ISPENDR1-4 ");
        for (uint32_t i = 1; i < 5; ++i) { uart_hex(rd32(0xFF841200UL + 4 * i)); uart_puts(" "); }
        uart_puts("GICD ISACTIVER1-4 ");
        for (uint32_t i = 1; i < 5; ++i) { uart_hex(rd32(0xFF841300UL + 4 * i)); uart_puts(" "); }
        uart_puts("\n");
    }
}

/* Wakes CPU 1 from the firmware's spin table (armstub8: CPU n waits for an address at 0xd8 + 8 n) into _start. */
static void start_stall_monitor(void) {
    __asm__ volatile("str %0, [%1]\ndc civac, %1\ndsb sy\nsev" ::"r"(0x80000ULL), "r"(0xe0UL) : "memory");
}

extern const uint8_t el1_payload_start[], el1_payload_end[];

/* The EL1 test is linked for GUEST_ENTRY_PA and carried in this image (pi4_el1_payload.S). Copied with EL2's MMU on,
 * so through the cache: clean it to the point of coherency, and drop stale instructions. */
static void load_guest(void) {
    const uint64_t len = (uint64_t)(el1_payload_end - el1_payload_start);
    volatile uint8_t *dst = (volatile uint8_t *)GUEST_ENTRY_PA;
    for (uint64_t i = 0; i < len; ++i) dst[i] = el1_payload_start[i];
    for (uint64_t a = GUEST_ENTRY_PA & ~63ULL; a < GUEST_ENTRY_PA + len; a += 64) __asm__ volatile("dc civac, %0" ::"r"(a));
    __asm__ volatile("dsb sy\nic iallu\ndsb sy\nisb" ::: "memory");
    uart_puts("[PI4-EL2] EL1 test copied to ");
    uart_hex(GUEST_ENTRY_PA);
    uart_puts(", ");
    uart_hex(len);
    uart_puts(" bytes\n");
}

static uint32_t fdt_be32(uint64_t addr) {
    const volatile uint8_t *b = (const volatile uint8_t *)addr;
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

/* Copy a plan's pieces into the kernel's memory (EL2's MMU is on, so through the cache), clean them to the point of
 * coherency and drop stale instructions. The plan's magic is erased: RAM keeps it across a watchdog reset, and a start
 * without a new image must not find the old one. Returns the plan, or 0 if there is none. */
static const struct pi4_plan *load_plan(void) {
    volatile struct pi4_plan *plan = (volatile struct pi4_plan *)STAGE_PA;
    if (plan->magic != PLAN_MAGIC || plan->count == 0 || plan->count > PLAN_MOST) return 0;
    static struct pi4_plan copy;
    copy.magic = plan->magic;
    copy.count = plan->count;
    copy.entry = plan->entry;
    copy.boot_args = plan->boot_args;
    for (uint32_t i = 0; i < copy.count; ++i) {
        copy.copy[i].dest = plan->copy[i].dest;
        copy.copy[i].offset = plan->copy[i].offset;
        copy.copy[i].bytes = plan->copy[i].bytes;
    }
    /* Zero the kernel's memory first, as Apple's hypervisor hands it over: on the board it held what Linux left, and
     * the kernel built page tables from it that pointed at address 0 (QEMU, which starts with zeroed RAM, never
     * showed it). boot_args, the plan's last piece but one, says where it is: physBase at +0x10, memSize at +0x18. */
    const struct pi4_copy *ba = 0;
    for (uint32_t i = 0; i < copy.count; ++i)
        if (copy.copy[i].dest == copy.boot_args) ba = &copy.copy[i];
    if (ba) {
        const uint64_t phys = *(const volatile uint64_t *)(STAGE_PA + ba->offset + 0x10);
        const uint64_t size = *(const volatile uint64_t *)(STAGE_PA + ba->offset + 0x18);
        uint64_t dczid;
        __asm__ volatile("mrs %0, dczid_el0" : "=r"(dczid));
        const uint64_t block = 4ULL << (dczid & 15);
        uart_puts("[PI4-EL2]   zero ");
        uart_hex(size);
        uart_puts(" bytes from ");
        uart_hex(phys);
        uart_puts("\n");
        if (!(dczid & 16) && !(phys & (block - 1)) && !(size & (block - 1)))
            for (uint64_t a = phys; a < phys + size; a += block) __asm__ volatile("dc zva, %0" ::"r"(a) : "memory");
        else
            for (uint64_t a = phys; a < phys + size; a += 8) *(volatile uint64_t *)a = 0;
        watchdog_set(15u << 16);
    }
    for (uint32_t i = 0; i < copy.count; ++i) {
        const struct pi4_copy *c = &copy.copy[i];
        const uint64_t *src = (const uint64_t *)(STAGE_PA + c->offset);
        uint64_t *dst = (uint64_t *)c->dest;
        const uint64_t words = (c->bytes + 7u) / 8u;
        uart_puts("[PI4-EL2]   copy ");
        uart_hex(c->bytes);
        uart_puts(" bytes to ");
        uart_hex(c->dest);
        uart_puts("\n");
        for (uint64_t w = 0; w < words; ++w) dst[w] = src[w];
        /* Clean and invalidate: EL2 keeps no line of the guest's memory. A clean-only line stays valid, and the
         * kernel writes its first page tables into this image with its MMU off; EL2 then read its own stale copy
         * (seen on the board, not in QEMU, which has no caches). */
        for (uint64_t a = c->dest & ~63ULL; a < c->dest + c->bytes; a += 64) __asm__ volatile("dc civac, %0" ::"r"(a));
    }
    plan->magic = 0;
    __asm__ volatile("dc civac, %0\ndsb sy\nic iallu\ndsb sy\nisb" ::"r"(STAGE_PA) : "memory");
    return &copy;
}

/* The Apple device tree's /chosen "firmware-fdt" (pack_pi4.py reserves 16 zero bytes): the firmware's own device tree,
 * <u64 pa, u64 size>, as the Pi 5's Stage-1 records it. boards/raspberry-pi-5/kext/boot_device.cpp reads
 * root=PARTUUID= from its /chosen "bootargs" (cmdline.txt). The Apple tree is one of the plan's pieces; a property is
 * a 32-byte name and a 32-bit length before its value. */
static void record_firmware_fdt(const struct pi4_plan *plan, uint64_t dtb) {
    if (!dtb || dtb >= 0x40000000ULL || (dtb & 7u) || fdt_be32(dtb) != 0xd00dfeedu) return;
    static const char name[32] = "firmware-fdt";
    for (uint32_t i = 0; i < plan->count; ++i) {
        const struct pi4_copy *c = &plan->copy[i];
        if (c->bytes > 0x100000u) continue; /* the kernel and the RAM disk */
        for (uint64_t a = c->dest; a + 52u <= c->dest + c->bytes; a += 4) {
            const volatile uint8_t *p = (const volatile uint8_t *)a;
            uint32_t k = 0;
            while (k < 32u && p[k] == (uint8_t)name[k]) ++k;
            if (k < 32u || (*(const volatile uint32_t *)(a + 32) & 0x7fffffffu) != 16u) continue;
            volatile uint64_t *v = (volatile uint64_t *)(a + 36);
            v[0] = dtb;
            v[1] = fdt_be32(dtb + 4);
            __asm__ volatile("dc civac, %0\ndc civac, %1\ndsb sy" ::"r"(a + 36), "r"(a + 51) : "memory");
            uart_puts("[PI4-EL2] firmware device tree recorded in /chosen firmware-fdt\n");
            return;
        }
    }
}

void el2_main(uint64_t dtb) {
    /* A test start must come back by itself: 15 s, the countdown's most. The EL1 test resets earlier. */
    watchdog_set(15u << 16);
    uart_puts("\n[PI4-EL2] Malum EL2 stub for the Raspberry Pi 4\n");
    uart_puts("[PI4-EL2] MIDR=");
    uart_hex(SYSREG(midr_el1));
    uart_puts(" CurrentEL=");
    uart_hex((SYSREG(CurrentEL) >> 2) & 3);
    uart_puts(" device tree=");
    uart_hex(dtb);
    if (dtb && dtb < 0x40000000ULL && fdt_be32(dtb) == 0xd00dfeedu) {
        uart_puts(" (");
        uart_hex(fdt_be32(dtb + 4));
        uart_puts(" bytes)");
    }
    uart_puts("\n");

    wr32(PI4_LOCAL_PRESCALER, PRESCALER_24MHZ);
    __asm__ volatile("dsb sy\nisb" ::: "memory");
    uart_puts("[PI4-EL2] counter prescaler set for 24 MHz; CNTFRQ_EL0 still says ");
    uart_hex(SYSREG(cntfrq_el0));
    uart_puts("\n");
    { /* the counter's rate against the 1 MHz system timer, over 0.5 s */
        const uint32_t c0 = rd32(0xFE003004UL);
        const uint64_t p0 = SYSREG(cntpct_el0);
        while (rd32(0xFE003004UL) - c0 < 500000u) {}
        const uint64_t ticks = SYSREG(cntpct_el0) - p0;
        uart_puts("[PI4-EL2] counter ticks in 0.5 s of the system timer: ");
        uart_hex(ticks);
        uart_puts(" (24 MHz would be 0xb71b00)\n");
    }
    { /* the CPU clock: PMU cycles in 0.1 s of the system timer (counter 31, PMCCNTR, enabled for EL2 only here) */
        __asm__ volatile("msr pmccfiltr_el0, %0\nmsr pmcr_el0, %1\nmsr pmcntenset_el0, %2\nisb"
                         ::"r"(1ULL << 27), "r"(1ULL | (1ULL << 6)), "r"(1ULL << 31));
        uint64_t c0, c1;
        const uint32_t t0 = rd32(0xFE003004UL);
        __asm__ volatile("mrs %0, pmccntr_el0" : "=r"(c0));
        while (rd32(0xFE003004UL) - t0 < 100000u) {}
        __asm__ volatile("mrs %0, pmccntr_el0" : "=r"(c1));
        __asm__ volatile("msr pmcntenclr_el0, %0\nmsr pmcr_el0, xzr\nisb" ::"r"(1ULL << 31));
        uart_puts("[PI4-EL2] CPU clock: ");
        uart_hex((c1 - c0) / 100000u);
        uart_puts(" MHz\n");
    }

    shadow_mmu_init();
    g_print_lock_on = 1;
    uart_puts("[PI4-EL2] shadow MMU on: stage 2 and EL2's MMU, 16 KiB guest tables shadowed in 4 KiB\n");
    const struct pi4_plan *plan = load_plan();
    if (plan) {
        record_firmware_fdt(plan, dtb);
        el2_setup_cpu(0);
        uart_puts("[PI4-EL2] entering Apple's kernel at EL1 @ ");
        uart_hex(plan->entry);
        uart_puts(", boot_args ");
        uart_hex(plan->boot_args);
        uart_puts("\n");
        g_mon.started = 1;
        mon_clean();
        if (PI4_CPUS == 1) start_stall_monitor(); /* CPU 1 watches CPU 0; with SMP it runs XNU */
        uart_flush();
        enter_el1(plan->entry, plan->boot_args);
    }
    uart_puts("[PI4-EL2] no kernel image at ");
    uart_hex(STAGE_PA);
    uart_puts(": the EL1 test\n");
    load_guest();
    el2_setup_cpu(0);
    uart_puts("[PI4-EL2] entering the EL1 test\n");
    enter_el1(GUEST_ENTRY_PA, dtb);
}
