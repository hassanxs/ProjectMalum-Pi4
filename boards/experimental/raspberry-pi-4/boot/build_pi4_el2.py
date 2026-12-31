#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Builds the Raspberry Pi 4's EL2 stub, with the shadow MMU and its EL1 test, and with --qemu runs it on raspi4b.

The image is build/work/raspberry-pi-4/pi4_el2.img. On the board it goes into malum/ on the boot partition, started
once through tryboot (README.md in the folder above). It holds none of Apple's files.
"""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
OUT = ROOT / "build/work/raspberry-pi-4"
SOURCES = ["pi4_el2.S", "pi4_el2.c", "pi4_shadow_mmu.c", "pi4_el1_payload.S"]
EL1_SOURCES = ["pi4_el1_test.S", "pi4_el1_test.c"]
CFLAGS = [*(["-DPI4_TRAP_WFE"] if os.environ.get("PI4_TRAP_WFE") else []),
          *([f"-DPI4_RUN_SECONDS={int(os.environ['PI4_RUN_SECONDS'])}"] if os.environ.get("PI4_RUN_SECONDS") else []),
          *(["-DPI4_TRAP_UART"] if os.environ.get("PI4_TRAP_UART") else []),
          f"-DPI4_CPUS={int(os.environ.get('PI4_CPUS', '4'))}", "-ffreestanding", "-nostdlib", "-nostartfiles", "-mgeneral-regs-only", "-mcpu=cortex-a72+nocrypto", "-mno-outline-atomics",
          "-O2", "-fno-pie", "-no-pie", "-fno-stack-protector", "-Wall", "-Wextra", "-Werror",
          "-Wl,--build-id=none", "-Wl,--no-warn-rwx-segments"]


def build(for_qemu: bool = False) -> Path:
    """The board's image, or with for_qemu one that never starts the watchdog (QEMU's resets at once)."""
    cc = shutil.which("aarch64-linux-gnu-gcc")
    if not cc:
        sys.exit("aarch64-linux-gnu-gcc is missing: apt install gcc-aarch64-linux-gnu")
    OUT.mkdir(parents=True, exist_ok=True)
    name = "pi4_el2_qemu" if for_qemu else "pi4_el2"
    elf, img = OUT / f"{name}.elf", OUT / f"{name}.img"
    defines = ["-DPI4_EL2_QEMU"] if for_qemu else []
    # The EL1 test first: its own link at 0x40000000, carried in the stub as data (pi4_el1_payload.S).
    el1_elf, el1_bin = OUT / f"{name}_el1.elf", OUT / f"{name}_el1.bin"
    subprocess.run([cc, *CFLAGS, *defines, "-T", str(HERE / "pi4_el1_test.ld"), "-o", str(el1_elf),
                    *(str(HERE / s) for s in EL1_SOURCES)], check=True)
    subprocess.run(["aarch64-linux-gnu-objcopy", "-O", "binary", str(el1_elf), str(el1_bin)], check=True)
    subprocess.run([cc, *CFLAGS, *defines, f'-DEL1_BIN="{el1_bin}"', "-I", str(HERE),
                    "-T", str(HERE / "pi4_el2.ld"), "-o", str(elf),
                    *(str(HERE / s) for s in SOURCES)], check=True)
    subprocess.run(["aarch64-linux-gnu-objcopy", "-O", "binary", str(elf), str(img)], check=True)
    print(f"{img} ({img.stat().st_size} bytes)")
    return img


def qemu(img: Path, seconds: int) -> int:
    cmd = ["qemu-system-aarch64", "-M", "raspi4b", "-kernel", str(img), "-serial", "stdio",
           "-display", "none", "-monitor", "none"]
    try:
        return subprocess.run(cmd, timeout=seconds).returncode
    except subprocess.TimeoutExpired:
        return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--qemu", action="store_true", help="run the QEMU build on raspi4b afterwards")
    ap.add_argument("--seconds", type=int, default=6, help="how long QEMU runs (default 6)")
    args = ap.parse_args()
    build()
    return qemu(build(for_qemu=True), args.seconds) if args.qemu else 0


if __name__ == "__main__":
    sys.exit(main())
