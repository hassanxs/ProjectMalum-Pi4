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
#define HCR_DC    (1ULL << 12)
#define HCR_TID3  (1ULL << 18)
#define HCR_TSC   (1ULL << 19)
#define HCR_TIDCP (1ULL << 20)
#define HCR_TTLB  (1ULL << 25)
#define HCR_TVM   (1ULL << 26)
#define HCR_RW    (1ULL << 31)

#define GUEST_ENTRY_PA 0x40000000ULL /* the EL1 test now, Apple's kernel later */
#define MALUM_HVC_PT_ATOMIC 0x77770010ULL /* an atomic on a page table (shadow_mmu_lse_hvc) */
#define MALUM_HVC_REFETCH   0x77770001ULL /* EL0_UNHANDLED; the shim's lookup reports too */
/* The Pi 4 stub's own: the shadow MMU's counters, for tests. x1 = roots built, x2 = evictions, x3 = root loads,
 * x4 = peak shadow pool use in bytes, x5 = faults the shadow MMU counted. */
#define PI4_HVC_SHADOW_STATS 0x77770021ULL

#define PSCI_VERSION       0x84000000ULL
#define PSCI_CPU_ON        0xc4000003ULL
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

static void uart_putc(char c) {
    while (rd32(PI4_UART_BASE + 0x18) & (1u << 5)) {}
    wr32(PI4_UART_BASE, (uint32_t)(unsigned char)c);
}

static void uart_puts(const char *s) {
    for (; *s; s++) {
        if (*s == '\n') uart_putc('\r');
        uart_putc(*s);
    }
}

static void uart_flush(void) {
    while (rd32(PI4_UART_BASE + 0x18) & (1u << 3)) {} /* FR.BUSY */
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
static void watchdog_set(uint32_t ticks) {
#ifdef PI4_EL2_QEMU
    (void)ticks; /* QEMU's power manager resets at once */
#else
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

static void el2_setup_cpu(uint64_t cpu) {
    uint64_t midr = SYSREG(midr_el1);
    /* EL1 is AArch64 with stage 2 on. The shadow MMU traps its translation registers (TVM), TLB maintenance (TTLB)
     * and ID registers (TID3, to offer 16 KiB pages); SMC and IMPLEMENTATION DEFINED registers trap too. DC makes
     * the guest's accesses cacheable until it turns its MMU on, so EL2's cacheable view of its page tables stays
     * current; the shadow MMU clears it then. WFI and WFE are not trapped: EL1 takes the GIC-400's interrupts
     * itself (IMO = 0), the Pi 3's software interrupt controller isn't needed. */
    uint64_t hcr = HCR_RW | HCR_VM | HCR_TVM | HCR_TTLB | HCR_TID3 | HCR_TIDCP | HCR_TSC | HCR_DC;
    __asm__ volatile("msr hcr_el2, %0" ::"r"(hcr));
    __asm__ volatile("msr cnthctl_el2, %0" ::"r"(3ULL)); /* EL1 may use the physical counter and timer */
    __asm__ volatile("msr cntvoff_el2, %0" ::"r"(0ULL));
    __asm__ volatile("msr cptr_el2, %0" ::"r"(0x33ffULL)); /* no FP/SIMD traps */
    /* Reset leaves these unknown and the OS lock on, which would mask the software steps the shadow MMU uses. */
    __asm__ volatile("mrs x9, pmcr_el0\nubfx x9, x9, #11, #5\nmsr mdcr_el2, x9" ::: "x9");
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

void el2_handle_irq(TrapFrame *tf) {
    /* With IMO = 0 no physical IRQ is routed here. */
    el2_handle_unhandled(tf);
    for (;;) __asm__ volatile("wfe");
}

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
        tf->x[0] = (tf->x[1] == PSCI_SYSTEM_RESET || tf->x[1] == PSCI_SYSTEM_OFF) ? 0ULL : PSCI_NOT_SUPPORTED;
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
        tf->x[0] = 0ULL; /* there is no relay on this board yet */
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
    default:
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

void el2_handle_sync(TrapFrame *tf) {
    const uint64_t esr = SYSREG(esr_el2);
    const uint32_t ec = (uint32_t)((esr >> 26) & 0x3f);
    const uint32_t iss = (uint32_t)(esr & 0x1ffffff);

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
        if (shadow_mmu_handle_s2_dabt(tf, esr, far, hpfar)) return;
    }
    if (ec == 0x32u && shadow_mmu_handle_step(tf)) return;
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

void el2_secondary_main(uint64_t cpu) {
    (void)cpu;
    for (;;) __asm__ volatile("wfe"); /* the firmware keeps the others in its spin table; nothing comes here yet */
}

extern _Noreturn void enter_el1(uint64_t entry, uint64_t x0);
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

    shadow_mmu_init();
    uart_puts("[PI4-EL2] shadow MMU on: stage 2 and EL2's MMU, 16 KiB guest tables shadowed in 4 KiB\n");
    load_guest();
    el2_setup_cpu(0);
    uart_puts("[PI4-EL2] entering the EL1 test\n");
    enter_el1(GUEST_ENTRY_PA, dtb);
}
