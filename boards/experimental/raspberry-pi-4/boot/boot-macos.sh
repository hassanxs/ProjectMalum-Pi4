#!/bin/sh
# SPDX-License-Identifier: MIT
# Start macOS once from Raspberry Pi OS on a Pi 4: run with sudo. The Pi has no clock chip, so the current time goes
# into the kernel line first (malum_time=<UTC seconds> in malum/cmdline.txt, read by kext/pi4_rtc.cpp); then the
# firmware boots tryboot.txt, and the next power-up starts Pi OS again.
set -eu
BOOT=${MALUM_BOOT_DIR:-/boot/firmware}
LINE="$BOOT/malum/cmdline.txt"
for f in "$BOOT/tryboot.txt" "$BOOT/malum/pi4_el2.img" "$BOOT/malum/pi4_malum.img" "$LINE"; do
    [ -f "$f" ] || { echo "missing $f" >&2; exit 1; }
done
if ! timedatectl show -p NTPSynchronized --value 2>/dev/null | grep -qx yes; then
    echo "warning: the clock is not synchronized (no network?); macOS gets $(date -u)" >&2
fi
now=$(date -u +%s)
# One line, no trailing newline: drop an old malum_time, then append the new one.
line=$(tr -d '\n' < "$LINE" | sed -E 's/(^| )malum_time=[0-9]*//g; s/ +$//')
printf '%s malum_time=%s' "$line" "$now" > "$LINE.new"
mv "$LINE.new" "$LINE"
sync
echo "macOS starts with the time $(date -u -d "@$now")"
[ "${MALUM_NO_REBOOT:-}" = 1 ] || reboot '0 tryboot'
