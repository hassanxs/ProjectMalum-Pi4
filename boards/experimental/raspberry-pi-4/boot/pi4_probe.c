// SPDX-License-Identifier: MIT
// Raspberry Pi 4 EL2 probe: the first code of ours on the board. It checks what the EL2 stub will rely on and
// prints it on the PL011 (GPIO 14/15 with dtoverlay=disable-bt), then parks:
//   - that the firmware enters at EL2 with a device tree in x0;
//   - the CPU (Cortex-A72 r0p3 on BCM2711) and the generic timer's frequency, before and after setting the local
//     prescaler for 24 MHz;
//   - that the GIC-400's distributor and CPU interface answer at their BCM2711 addresses.
// Its first step starts the watchdog, which restarts the board into its normal config.txt 15 seconds later.
// Written from general knowledge of the Arm architecture and the measurements in PI4-PORTING-PLAN.md §5/§6.
#include <stdint.h>

#define PI4_UART_BASE       0xFE201000UL /* PL011 UART0 */
#define PI4_GICD_BASE       0xFF841000UL /* GIC-400 distributor */
#define PI4_GICC_BASE       0xFF842000UL /* GIC-400 CPU interface */
#define PI4_LOCAL_BASE      0xFF800000UL /* ARM local peripherals */
#define PI4_LOCAL_CONTROL   (PI4_LOCAL_BASE + 0x00)
#define PI4_LOCAL_PRESCALER (PI4_LOCAL_BASE + 0x08)

#define PI4_PM_BASE         0xFE100000UL /* power manager, with the watchdog */
#define PM_RSTC             0x1cu
#define PM_WDOG             0x24u        /* countdown, 65536 ticks a second, 20 bits */
#define PM_PASSWORD         0x5a000000u
#define PM_FULL_RESET       0x20u

#define FDT_MAGIC 0xd00dfeedu

static inline uint32_t rd32(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline void wr32(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }

#define SYSREG(name) ({ uint64_t _v; __asm__ volatile("mrs %0, " #name : "=r"(_v)); _v; })

static void uart_putc(char c) {
    while (rd32(PI4_UART_BASE + 0x18) & (1u << 5)) {} /* FR.TXFF */
    wr32(PI4_UART_BASE + 0x00, (uint32_t)(unsigned char)c);
}

static void uart_puts(const char *s) {
    for (; *s; s++) {
        if (*s == '\n') uart_putc('\r');
        uart_putc(*s);
    }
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

static void kv(const char *k, uint64_t v) {
    uart_puts("[PI4-EL2] ");
    uart_puts(k);
    uart_puts(" = ");
    uart_hex(v);
    uart_puts("\n");
}

static uint32_t be32(const void *p) {
    const uint8_t *b = (const uint8_t *)p;
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

/* Counter ticks over a fixed number of loop iterations, to compare the rate before and after the prescaler. */
static uint64_t ticks_over_spin(void) {
    __asm__ volatile("isb");
    uint64_t t0 = SYSREG(cntpct_el0);
    for (volatile uint32_t i = 0; i < 2000000u; i++) {}
    __asm__ volatile("isb");
    return SYSREG(cntpct_el0) - t0;
}

void probe_exception(uint64_t esr, uint64_t far, uint64_t elr) {
    uart_puts("\n[PI4-EL2] EXCEPTION\n");
    kv("esr", esr);
    kv("far", far);
    kv("elr", elr);
}

/* Restart by the power manager's watchdog, so the board comes back by itself whatever happens after this: a hang, an
 * exception, or a UART that isn't on the pins. tryboot is for one start only, so the next start reads config.txt
 * again. Same block and numbers as the BCM2712's (drivers/bcm2712/watchdog_bcm2712.hpp has their sources), at the
 * BCM2711's address. PM_RSTS (0x20) is not touched. */
static void watchdog_start(uint32_t seconds) {
#ifdef PI4_PROBE_QEMU
    (void)seconds; /* QEMU's power manager resets at once instead of counting down */
#else
    wr32(PI4_PM_BASE + PM_WDOG, PM_PASSWORD | ((seconds << 16) & 0xfffffu));
    uint32_t rstc = rd32(PI4_PM_BASE + PM_RSTC);
    wr32(PI4_PM_BASE + PM_RSTC, PM_PASSWORD | (rstc & 0x00ffffffu & ~0x30u) | PM_FULL_RESET);
#endif
}

void probe_main(uint64_t dtb) {
    extern char probe_vectors[];
    watchdog_start(15); /* 20 bits of 65536 ticks: 15 s is the most */
    uint64_t el = (SYSREG(CurrentEL) >> 2) & 3;
    if (el == 2) __asm__ volatile("msr vbar_el2, %0; isb" ::"r"(probe_vectors));
    else if (el == 1) __asm__ volatile("msr vbar_el1, %0; isb" ::"r"(probe_vectors));

    uart_puts("\n[PI4-EL2] Malum Raspberry Pi 4 EL2 probe\n");
    kv("CurrentEL", el);
    kv("MIDR_EL1", SYSREG(midr_el1));
    kv("MPIDR_EL1", SYSREG(mpidr_el1));
    kv("ID_AA64MMFR0_EL1", SYSREG(id_aa64mmfr0_el1));

    kv("device tree", dtb);
    if (dtb && dtb < 0x40000000ull && be32((const void *)dtb) == FDT_MAGIC)
        kv("device tree size", be32((const uint8_t *)dtb + 4));
    else
        uart_puts("[PI4-EL2] no device tree in x0\n");

    /* Timer: the firmware leaves the counter at the crystal's 54 MHz. Apple's kernel wants 24 MHz, which the local
     * prescaler gives: rate = 54 MHz * prescaler / 2^31, so prescaler = 2^31 * 24 / 54. CNTFRQ_EL0 itself can only
     * be written at EL3, so the boot stub that runs there has to set it; here we only see whether a write to the
     * prescaler from EL2 takes effect, by comparing the counter's ticks over the same busy loop. */
    kv("CNTFRQ_EL0 from firmware", SYSREG(cntfrq_el0));
    kv("local control", rd32(PI4_LOCAL_CONTROL));
    uint32_t prescaler = rd32(PI4_LOCAL_PRESCALER);
    kv("local prescaler", prescaler);
    uint64_t before = ticks_over_spin();
    wr32(PI4_LOCAL_PRESCALER, 0x38E38E39u); /* 2^31 * 24 / 54, rounded up */
    __asm__ volatile("dsb sy; isb");
    kv("local prescaler after write", rd32(PI4_LOCAL_PRESCALER));
    uint64_t after = ticks_over_spin();
    wr32(PI4_LOCAL_PRESCALER, prescaler); /* put back what the firmware set */
    __asm__ volatile("dsb sy; isb");
    kv("ticks per spin at firmware prescaler", before);
    kv("ticks per spin at 24 MHz prescaler", after);

    /* GIC-400: GICD_TYPER, GICD_IIDR and GICC_IIDR. A GIC-400 reports implementer 0x43B (Arm). */
    kv("GICD_CTLR", rd32(PI4_GICD_BASE + 0x000));
    kv("GICD_TYPER", rd32(PI4_GICD_BASE + 0x004));
    kv("GICD_IIDR", rd32(PI4_GICD_BASE + 0x008));
    kv("GICC_IIDR", rd32(PI4_GICC_BASE + 0x0FC));
    uint32_t typer = rd32(PI4_GICD_BASE + 0x004);
    kv("GIC interrupt lines", ((typer & 0x1f) + 1) * 32);
    kv("GIC CPUs", ((typer >> 5) & 7) + 1);

#ifdef PI4_PROBE_QEMU
    uart_puts("[PI4-EL2] probe done (QEMU build: no watchdog), parking CPU 0\n");
#else
    uart_puts("[PI4-EL2] probe done; the watchdog restarts the board within 15 s of the start\n");
#endif
}
