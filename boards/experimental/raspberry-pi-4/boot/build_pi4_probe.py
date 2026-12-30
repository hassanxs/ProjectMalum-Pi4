#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Builds the Raspberry Pi 4 EL2 probe and, with --qemu, runs it on QEMU's raspi4b.

The image is build/work/raspberry-pi-4/pi4_probe.img. On the board it goes into malum/ on the boot partition with
../config/tryboot.txt; README.md in the folder above has the steps. The probe has none of Apple's files in it.
"""
import argparse
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
OUT = ROOT / "build/work/raspberry-pi-4"
CFLAGS = ["-ffreestanding", "-nostdlib", "-nostartfiles", "-mgeneral-regs-only", "-mcpu=cortex-a72+nocrypto",
          "-O2", "-fno-pie", "-no-pie", "-Wall", "-Wextra", "-Werror",
          "-Wl,--build-id=none", "-Wl,--no-warn-rwx-segments"]


def build(for_qemu: bool = False) -> Path:
    """The board's image, or with for_qemu one without the watchdog (QEMU's resets at once)."""
    cc = shutil.which("aarch64-linux-gnu-gcc")
    if not cc:
        sys.exit("aarch64-linux-gnu-gcc is missing: apt install gcc-aarch64-linux-gnu")
    OUT.mkdir(parents=True, exist_ok=True)
    name = "pi4_probe_qemu" if for_qemu else "pi4_probe"
    elf, img = OUT / f"{name}.elf", OUT / f"{name}.img"
    defines = ["-DPI4_PROBE_QEMU"] if for_qemu else []
    subprocess.run([cc, *CFLAGS, *defines, "-T", str(HERE / "pi4_probe.ld"), "-o", str(elf),
                    str(HERE / "pi4_start.S"), str(HERE / "pi4_probe.c")], check=True)
    subprocess.run(["aarch64-linux-gnu-objcopy", "-O", "binary", str(elf), str(img)], check=True)
    print(f"{img} ({img.stat().st_size} bytes)")
    return img


def qemu(img: Path, seconds: int) -> int:
    cmd = ["qemu-system-aarch64", "-M", "raspi4b", "-kernel", str(img), "-serial", "stdio",
           "-display", "none", "-monitor", "none"]
    try:
        return subprocess.run(cmd, timeout=seconds).returncode
    except subprocess.TimeoutExpired:
        return 0  # the probe parks; QEMU never exits by itself


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--qemu", action="store_true", help="run the image on QEMU's raspi4b afterwards")
    ap.add_argument("--seconds", type=int, default=5, help="how long QEMU runs (default 5)")
    args = ap.parse_args()
    build()
    return qemu(build(for_qemu=True), args.seconds) if args.qemu else 0


if __name__ == "__main__":
    sys.exit(main())
