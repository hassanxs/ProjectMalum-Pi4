#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build the bare-metal Cortex-A72 check and run it on QEMU's raspi4b machine. Needs aarch64-linux-gnu-gcc and
# qemu-system-aarch64 9.0 or newer. Output goes to stdout; QEMU is stopped after a few seconds.
set -euo pipefail
cd "$(dirname "$0")"
OUT=${OUT:-/tmp/qemu-a72-check}
mkdir -p "$OUT"

aarch64-linux-gnu-gcc -ffreestanding -nostdlib -nostartfiles -mgeneral-regs-only -O1 -fno-pie -no-pie \
    -Wall -Wextra -Werror -T link.ld -o "$OUT/check.elf" start.S main.c
aarch64-linux-gnu-objcopy -O binary "$OUT/check.elf" "$OUT/check.img"

timeout 10 qemu-system-aarch64 -M raspi4b -cpu cortex-a72 -kernel "$OUT/check.img" \
    -serial stdio -display none -monitor none || true
