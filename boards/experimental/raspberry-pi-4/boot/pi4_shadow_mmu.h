/* SPDX-License-Identifier: MIT */
/* The Raspberry Pi 4's shadow MMU: Apple's kernel builds 16 KiB page tables, the Cortex-A72 walks only 4 KiB and
 * 64 KiB ones, so EL2 keeps 4 KiB copies of them. pi4_shadow_mmu.c is Pumila's shadow_mmu.c for the Pi 3
 * (github.com/msfbeast/pumila, 065b68e, MIT) with the Pi 4's memory layout; this header replaces the Pi 3 headers
 * it included (smp.h, pi3_layout.h, bcm2837_hw.h, shadow_mmu.h). */
#ifndef PI4_SHADOW_MMU_H
#define PI4_SHADOW_MMU_H

#include <stdint.h>

/* One core until the second milestone (M3) starts the others. */
#ifndef PI4_CPUS
#define PI4_CPUS 1
#endif

/* Memory, as measured on the 8 GB board (PI4-PORTING-PLAN.md §5): RAM 0x0..0x3B3FFFFF (the rest of the first GiB is the
 * GPU's), 0x40000000..0xFBFFFFFF and 4..8 GiB; the peripherals from 0xFC000000 to 4 GiB.
 *
 *   0x00000000 .. 0x00080000  firmware stub, spin table, the EL2 stacks (pi4_el2.S)
 *   0x00080000 ..             the EL2 stub's image
 *   0x01000000 .. 0x02000000  EL2 tables and records, below
 *   0x02000000 .. 0x0C000000  pool of 4 KiB shadow tables, 160 MiB (40,960 pages)
 *   0x40000000 ..             the guest: the EL1 test now, Apple's kernel later
 *
 * Stage 2 hides 0..0x02000000 from EL1, makes the pool read-only (EL1's walks read it) and maps the rest of RAM and the
 * peripherals 1:1. Guest page tables must lie below PI4_GUEST_PT_END: stage 2 has 4 KiB pages, which it needs to
 * write-protect them, only there. */
#define PI4_ARENA_BASE      0x01000000ULL
#define PI4_ARENA_END       0x0C000000ULL
#define PI4_GUEST_RAM_BASE  0x0C000000ULL
#define PI4_GUEST_PT_END    0xFC000000ULL
#define PI4_MMIO_BASE       0xFC000000ULL
#define PI4_UART_PA         0xFE201000ULL /* PL011: read-only in stage 2 with PI4_TRAP_UART */
#define PI4_GICC_PA         0xFF842000ULL /* GIC-400 CPU interface, first page: no access in stage 2, EL2 does it */
#define PI4_LOW_RAM_END     0x3B400000ULL
#define PI4_DRAM_END        0x200000000ULL /* 8 GiB */
/* BCM2711 PCIe outbound window (the VL805 USB 3 controller's BAR): CPU 0x6_0000_0000, 1 GiB, PCI bus address
 * 0xC0000000 (Linux bcm2711.dtsi ranges). Its root-complex registers at 0xFD500000 are in the peripheral blocks. */
#define PI4_PCIE_WIN_PA     0x600000000ULL
#define PI4_PCIE_WIN_GIB    1u

typedef struct {
    uint64_t x[31];
    uint64_t elr;
    uint64_t spsr;
    uint64_t pad;
} TrapFrame;

/* Counters the shadow MMU keeps (Pumila's Pi3Stats). */
typedef struct {
    uint64_t translation, access_flag, no_leaf, mismatches;
    uint64_t pc, par, guest_root, shadow_root, guest_pte, shadow_pte[4];
} RefetchStats;

typedef struct {
    struct {
        uint64_t timers, sgi_from[4], user_irqs, faults, lock_wait_ticks;
    } cpu[4];
    uint64_t shadow_bytes, roots_built, evictions, root_loads;
    RefetchStats refetch[4];
} Pi4Stats;
extern Pi4Stats pi4_stats;

extern void uart_puts_raw(const char *s);
extern void uart_hex_raw(uint64_t v);

static inline unsigned cpu_index(void) {
#if PI4_CPUS > 1
    uint64_t id;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(id));
    return id & 3u;
#else
    return 0;
#endif
}

/* EL2 handlers run with IRQs masked. Never nest these locks, wait on another core or return to the guest while holding
 * one. A lock held for 2 s is a bug: say so instead of hanging silently (the watchdog restarts a test start). */
static inline void smp_lock(unsigned *lock) {
#if PI4_CPUS > 1
    if (!__atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE)) return;
    uint64_t start, now;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(start));
    for (unsigned n = 1; __atomic_load_n(lock, __ATOMIC_RELAXED) || __atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE); ++n) {
        __asm__ volatile("yield");
        if (n & 1023u) continue;
        __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now));
        if (now - start > 48000000ULL) {
            uart_puts_raw("[PI4-SMP] lock held for 2 s: ");
            uart_hex_raw((uint64_t)(uintptr_t)lock);
            uart_puts_raw(" cpu ");
            uart_hex_raw(cpu_index());
            uart_puts_raw("\n");
            for (;;) __asm__ volatile("wfe");
        }
    }
#else
    (void)lock;
#endif
}
static inline void smp_unlock(unsigned *lock) {
#if PI4_CPUS > 1
    __atomic_store_n(lock, 0, __ATOMIC_RELEASE);
#else
    (void)lock;
#endif
}

/* The Pi 3 code drew a red screen and stopped; the Pi 4 has only the serial console. A test start's watchdog restarts
 * the board after this. */
static inline void bcm_screen_alert(void) {}
static inline _Noreturn void pi3_halt(void) {
    uart_puts_raw("[PI4-EL2] shadow MMU stopped\n");
    for (;;) __asm__ volatile("wfe");
}

void shadow_mmu_init(void);
void shadow_mmu_init_cpu(void);
int shadow_mmu_handle_sysreg(TrapFrame *tf, uint32_t iss);
int shadow_mmu_handle_s2_dabt(TrapFrame *tf, uint64_t esr, uint64_t far, uint64_t hpfar);
int shadow_mmu_handle_step(TrapFrame *tf);
void shadow_mmu_sync_active_roots(void);
void shadow_mmu_lse_hvc(TrapFrame *tf);
int shadow_mmu_record_refetch(uint64_t pc, uint64_t marker, uint64_t par);
void shadow_mmu_debug_walk_user(uint64_t va);

#endif
