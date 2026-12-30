// SPDX-License-Identifier: MIT
/* EL2 stub for the Raspberry Pi 4 (BCM2711, 4 x Cortex-A72 r0p3): what Apple's kernel asks of a hypervisor, on the
 * Pi 4's GIC-400, PL011 and watchdog. The shape follows boards/raspberry-pi-5/boot/malum_el2.c, which runs on the
 * same GIC-400. What differs from the Pi 5:
 *   - The firmware's own armstub runs at EL3, not TF-A: there is no PSCI below us. SYSTEM_RESET uses the power
 *     manager's watchdog; CPU_ON is not there yet (the firmware's spin table will do).
 *   - The counter runs at 54 MHz from the crystal. EL2 sets the local prescaler for 24 MHz (measured on the board:
 *     the write takes effect from EL2), but CNTFRQ_EL0 can only be written at EL3 and still says 54 MHz.
 *   - The A72 has no 16 KiB pages, LSE or LRCPC: Apple's kernel needs the shadow MMU (PI4-PORTING-PLAN.md §4.1)
 *     before it can run here. Until then the stub enters a test program at EL1 (pi4_el1_test.c).
 * Written from general knowledge of the Arm architecture and the Pi 5's stub; the Pi 4's addresses were measured on
 * the board (README.md). */
#include <stdint.h>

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

#define HCR_RW    (1ULL << 31)
#define HCR_TSC   (1ULL << 19)
#define HCR_TIDCP (1ULL << 20)

#define PSCI_VERSION       0x84000000ULL
#define PSCI_CPU_ON        0xc4000003ULL
#define PSCI_SYSTEM_OFF    0x84000008ULL
#define PSCI_SYSTEM_RESET  0x84000009ULL
#define PSCI_FEATURES      0x8400000aULL
#define PSCI_NOT_SUPPORTED ((uint64_t)-1LL)

/* Malum's own HVCs, as the Pi 5's stub answers them (boards/raspberry-pi-5/boot/malum_el2.c). */
#define MALUM_HVC_TIMER_RELAY_ACK 0x77770007ULL
#define MALUM_HVC_BREADCRUMB      0x77770003ULL

typedef struct {
    uint64_t x[31];
    uint64_t elr;
    uint64_t spsr;
    uint64_t pad;
} TrapFrame;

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
    /* EL1 is AArch64; SMC and IMPLEMENTATION DEFINED system registers trap here. HCR_EL2.VM stays 0 until the
     * shadow MMU exists. WFI and WFE are not trapped: EL1 takes the GIC-400's interrupts itself (IMO = 0). */
    uint64_t hcr = HCR_RW | HCR_TIDCP | HCR_TSC;
    __asm__ volatile("msr hcr_el2, %0" ::"r"(hcr));
    __asm__ volatile("msr cnthctl_el2, %0" ::"r"(3ULL)); /* EL1 may use the physical counter and timer */
    __asm__ volatile("msr cntvoff_el2, %0" ::"r"(0ULL));
    __asm__ volatile("msr cptr_el2, %0" ::"r"(0x33ffULL)); /* no FP/SIMD traps */
    __asm__ volatile("msr mdcr_el2, %0" ::"r"(0ULL));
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
    switch (fid) {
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

void el2_handle_sync(TrapFrame *tf) {
    const uint64_t esr = SYSREG(esr_el2);
    const uint32_t ec = (uint32_t)((esr >> 26) & 0x3f);
    const uint32_t iss = (uint32_t)(esr & 0x1ffffff);

    if (ec == 0x16u || ec == 0x17u) { /* HVC, SMC */
        handle_call(tf);
        if (ec == 0x17u) tf->elr += 4; /* an SMC's ELR points at the SMC itself */
        return;
    }
    if (ec == 0x18u) { /* MSR/MRS of an IMPLEMENTATION DEFINED register: reads give 0, writes are dropped */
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
extern void el1_test_entry(void);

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

    el2_setup_cpu(0);
    uart_puts("[PI4-EL2] entering the EL1 test\n");
    enter_el1((uint64_t)(uintptr_t)el1_test_entry, dtb);
}
