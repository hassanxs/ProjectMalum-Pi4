#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# M0 of PI4-PORTING-PLAN.md, part 1 of 2: everything that needs no root.
# Collects firmware and board details, the live device tree, devices, dmesg, Linux's sanitised view of the
# CPU ID registers, and builds the idregs kernel module. Part 2, pi4-m0-root.sh, needs sudo: it loads the
# module to read the raw registers at EL1, and saves the firmware's device tree blob and the memory map.
#
# Run on the Pi as a normal user:  bash pi4-m0-collect.sh
# Needs gcc, dtc and the kernel headers (/lib/modules/$(uname -r)/build); it installs nothing.
# Output: ~/pi4-m0/. The device tree and dmesg contain the board's serial number and MAC addresses.
set -u

OUT="$HOME/pi4-m0"
rm -rf "$OUT"
mkdir -p "$OUT"
cd "$OUT" || exit 1

section() { echo "== $1" | tee -a progress.txt; }
run() { # run <file> <command...>: keep going on failure, record the exit status
    local file=$1; shift
    { echo "\$ $*"; "$@"; echo "[exit $?]"; } >>"$file" 2>&1
}

section "System, board and firmware"
run system.txt uname -a
run system.txt cat /etc/os-release
run system.txt cat /proc/device-tree/model
run system.txt grep -E "Revision|Model|Hardware" /proc/cpuinfo
run system.txt vcgencmd version
run system.txt vcgencmd get_mem arm
run system.txt vcgencmd get_mem gpu
run system.txt vcgencmd measure_clock arm
run system.txt vcgencmd get_throttled
run system.txt vcgencmd bootloader_version
run system.txt vcgencmd bootloader_config
run system.txt lscpu
run cpuinfo.txt cat /proc/cpuinfo
for f in /boot/firmware/config.txt /boot/config.txt /boot/firmware/cmdline.txt /boot/cmdline.txt; do
    [ -f "$f" ] && run boot-config.txt cat "$f"
done

section "Memory as Linux sees it"
run memory.txt free -b
run memory.txt sh -c 'od -An -tx1 /proc/device-tree/memory@0/reg'

section "Device tree, PCI, USB, network, kernel log"
# /proc/device-tree is world-readable and is the tree the firmware passed to Linux.
run dtc.txt dtc -I fs -O dts -o pi4-live.dts /proc/device-tree
run dmesg.txt dmesg
run devices.txt lspci -vvnn
run devices.txt lsusb -t
run devices.txt lsusb
run devices.txt ip -br link
run devices.txt ls /sys/bus/platform/devices

section "CPU ID registers as Linux shows them to programs"
# Linux emulates MRS of ID registers at EL0 and shows fields it does not expose as 0, so this is a lower bound.
cat >idregs-el0.c <<'SRC'
#include <stdio.h>
#define READ(name) ({ unsigned long v; __asm__ volatile("mrs %0, " name : "=r"(v)); v; })
int main(void) {
    printf("MIDR=%016lx\n", READ("S3_0_C0_C0_0"));
    printf("PFR0=%016lx PFR1=%016lx\n", READ("S3_0_C0_C4_0"), READ("S3_0_C0_C4_1"));
    printf("ISAR0=%016lx ISAR1=%016lx ISAR2=%016lx\n", READ("S3_0_C0_C6_0"), READ("S3_0_C0_C6_1"), READ("S3_0_C0_C6_2"));
    printf("MMFR0=%016lx MMFR1=%016lx MMFR2=%016lx\n", READ("S3_0_C0_C7_0"), READ("S3_0_C0_C7_1"), READ("S3_0_C0_C7_2"));
    printf("CTR_EL0=%016lx CNTFRQ_EL0=%lu\n", READ("S3_3_C0_C0_1"), READ("S3_3_C14_C0_0"));
    return 0;
}
SRC
if gcc -O1 -o idregs-el0 idregs-el0.c >idregs-el0.txt 2>&1; then run idregs-el0.txt ./idregs-el0; fi
run idregs-linux.txt grep -m1 Features /proc/cpuinfo
run idregs-linux.txt sh -c 'dmesg | grep -iE "CPU features|started at EL|GIC|arch_timer|psci|spin"'

section "Building the idregs module for part 2"
mkdir -p idregs && cd idregs || exit 1
cat >idregs.c <<'SRC'
// SPDX-License-Identifier: MIT
// Prints the AArch64 ID registers of every online CPU to the kernel log. Load, then remove at once.
// Generic S3_x_Cx_Cx_x names are used so older assemblers accept them. Reserved ID encodings read as zero on ARMv8.0.
#include <linux/module.h>
#include <linux/smp.h>

#define READ(name) ({ u64 v; asm volatile("mrs %0, " name : "=r"(v)); v; })

static void dump(void *unused) {
    int cpu = smp_processor_id();
    pr_info("malum-idregs cpu%d MIDR=%016llx REVIDR=%016llx MPIDR=%016llx\n", cpu,
            READ("S3_0_C0_C0_0"), READ("S3_0_C0_C0_6"), READ("S3_0_C0_C0_5"));
    pr_info("malum-idregs cpu%d PFR0=%016llx PFR1=%016llx DFR0=%016llx\n", cpu,
            READ("S3_0_C0_C4_0"), READ("S3_0_C0_C4_1"), READ("S3_0_C0_C5_0"));
    pr_info("malum-idregs cpu%d ISAR0=%016llx ISAR1=%016llx ISAR2=%016llx\n", cpu,
            READ("S3_0_C0_C6_0"), READ("S3_0_C0_C6_1"), READ("S3_0_C0_C6_2"));
    pr_info("malum-idregs cpu%d MMFR0=%016llx MMFR1=%016llx MMFR2=%016llx\n", cpu,
            READ("S3_0_C0_C7_0"), READ("S3_0_C0_C7_1"), READ("S3_0_C0_C7_2"));
    pr_info("malum-idregs cpu%d CTR=%016llx CLIDR=%016llx CNTFRQ=%llu CurrentEL=%llu\n", cpu,
            READ("S3_3_C0_C0_1"), READ("S3_1_C0_C0_1"), READ("S3_3_C14_C0_0"), READ("S3_0_C4_C2_2") >> 2);
}

static int __init idregs_init(void) {
    on_each_cpu(dump, NULL, 1);
    return 0;
}

static void __exit idregs_exit(void) {}

module_init(idregs_init);
module_exit(idregs_exit);
MODULE_LICENSE("Dual MIT/GPL");
MODULE_DESCRIPTION("Print AArch64 ID registers (Project Malum Pi 4 survey)");
SRC
printf 'obj-m += idregs.o\n' >Makefile
if make -C "/lib/modules/$(uname -r)/build" M="$PWD" modules >../idregs-build.txt 2>&1; then
    echo "Module built: $PWD/idregs.ko. Now run: sudo bash ~/pi4-m0-root.sh" | tee -a ../progress.txt
else
    echo "The module did not build; see idregs-build.txt" | tee -a ../progress.txt
fi
