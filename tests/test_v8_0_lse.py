#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The kernel LSE emulation for ARMv8.0 cores (core/kernel/v8_0_lse_el1.c) against the real instructions, under
qemu-aarch64 -cpu max (test_v8_0_lse.c). The emulator is built for plain ARMv8.0, the test cases with LSE."""
from __future__ import annotations

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

KERNEL = Path(__file__).resolve().parents[1] / "core/kernel"
SOURCE = Path(__file__).with_suffix(".c")
CC = "aarch64-linux-gnu-gcc"


@unittest.skipUnless(shutil.which(CC) and shutil.which("qemu-aarch64"), "needs aarch64-linux-gnu-gcc and qemu-aarch64")
class TestV80Lse(unittest.TestCase):
    def test_against_real_instructions(self) -> None:
        common = ["-O2", "-Wall", "-Wextra", "-Werror", "-I", str(KERNEL)]
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / "test_v8_0_lse"
            objs = []
            for name in ("v8_0_lse_el1.c", "v8_0_crypto.c", "v8_0_vregs.S"):  # the emulator falls through to crypto
                obj = Path(td) / (name + ".o")
                flags = [] if name.endswith(".S") else ["-mgeneral-regs-only", "-mno-outline-atomics",
                                                        "-DMALUM_V8_0_NO_ALIVE"]
                subprocess.run([CC, *common, "-march=armv8-a", *flags, "-c", str(KERNEL / name), "-o", str(obj)],
                               check=True)
                objs.append(str(obj))
            subprocess.run([CC, *common, "-march=armv8.1-a", "-static", str(SOURCE), *objs, "-o", str(exe)],
                           check=True)
            out = subprocess.run(["qemu-aarch64", "-cpu", "max", str(exe)], capture_output=True, text=True,
                                 timeout=600)
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
        self.assertEqual(out.stdout.splitlines()[-1], "PASS")


if __name__ == "__main__":
    unittest.main()
