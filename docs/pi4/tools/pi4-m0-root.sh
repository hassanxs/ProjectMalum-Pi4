#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# M0 of PI4-PORTING-PLAN.md, part 2 of 2. Run after pi4-m0-collect.sh:  sudo bash ~/pi4-m0-root.sh
# It loads the idregs module that part 1 built, which prints the raw CPU ID registers to the kernel log, and removes it
# again. It also copies the firmware's device tree blob and the physical memory map. It changes nothing else.
set -u

if [ "$(id -u)" != 0 ]; then
    echo "Run it with sudo: sudo bash $0" >&2
    exit 1
fi
USER_HOME=$(getent passwd "${SUDO_USER:-root}" | cut -d: -f6)
OUT="$USER_HOME/pi4-m0"
KO="$OUT/idregs/idregs.ko"
if [ ! -f "$KO" ]; then
    echo "$KO is missing: run bash pi4-m0-collect.sh first, as your normal user." >&2
    exit 1
fi

# Tag this run in the log so only its lines are kept.
TAG="malum-m0-$(date +%s)"
echo "$TAG" >/dev/kmsg
insmod "$KO" && rmmod idregs
dmesg | sed -n "/$TAG/,\$p" | grep malum-idregs >"$OUT/idregs.txt"
echo "$(wc -l <"$OUT/idregs.txt") register lines saved in $OUT/idregs.txt"

cp /sys/firmware/fdt "$OUT/pi4.dtb"
dtc -I dtb -O dts -o "$OUT/pi4.dts" "$OUT/pi4.dtb" 2>"$OUT/dtc-blob.txt"
cat /proc/iomem >"$OUT/iomem.txt"
chown -R "${SUDO_USER:-root}:" "$OUT"
echo "Done. Part 2 output is in $OUT"
