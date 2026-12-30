#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The AES, SHA-1, SHA-256 and PMULL emulation for ARMv8.0 cores (core/kernel/v8_0_crypto.c, test_v8_0_crypto.c):
on the host against a hash recorded where the real instructions agreed, and under qemu-aarch64 against the real
instructions themselves, with the vector register access (v8_0_vregs.S). From Pumila's tests/test_pi3_crypto.py."""
from __future__ import annotations

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

KERNEL = Path(__file__).resolve().parents[1] / "core/kernel"
SOURCE = Path(__file__).with_suffix(".c")
FLAGS = ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O2", "-I", str(KERNEL)]


def run(exe: Path, *prefix: str) -> list[str]:
    out = subprocess.run([*prefix, str(exe)], capture_output=True, text=True, timeout=600)
    if out.returncode != 0:
        raise AssertionError(out.stderr + out.stdout)
    return out.stdout.splitlines()


class TestV80Crypto(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "no host C compiler")
    def test_host_hash(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / "test_v8_0_crypto"
            subprocess.run(["cc", *FLAGS, str(SOURCE), str(KERNEL / "v8_0_crypto.c"), "-o", str(exe)], check=True)
            lines = run(exe)
        self.assertEqual(lines[-1], "PASS")
        self.assertIn("hash: ok", lines)

    @unittest.skipUnless(shutil.which("aarch64-linux-gnu-gcc") and shutil.which("qemu-aarch64"),
                         "needs aarch64-linux-gnu-gcc and qemu-aarch64")
    def test_against_real_instructions(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / "test_v8_0_crypto"
            subprocess.run(["aarch64-linux-gnu-gcc", *FLAGS, "-static", "-march=armv8-a+crypto", str(SOURCE),
                            str(KERNEL / "v8_0_crypto.c"), str(KERNEL / "v8_0_vregs.S"), "-o", str(exe)], check=True)
            lines = run(exe, "qemu-aarch64", "-cpu", "max")
        self.assertEqual(lines[-1], "PASS")
        self.assertIn("compared with real instructions", lines)
        self.assertIn("registers: ok", lines)


if __name__ == "__main__":
    unittest.main()
