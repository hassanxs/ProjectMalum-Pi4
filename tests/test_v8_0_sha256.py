#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""core/kernel/v8_0_sha256.c, which stands in for corecrypto's AccelerateCrypto_SHA256_compress on ARMv8.0 cores:
compiled for the host and checked against hashlib on messages of every length from 0 to 300 bytes and a few large."""
from __future__ import annotations

import hashlib
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

KERNEL = Path(__file__).resolve().parents[1] / "core/kernel"
DRIVER = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void v8_sha256_compress(uint32_t state[8], size_t blocks, const uint8_t *data);
int main(void) {
    static uint8_t buf[1 << 20];
    size_t n = fread(buf, 1, sizeof buf - 128, stdin);
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    size_t full = n / 64;
    v8_sha256_compress(h, full, buf);
    uint8_t tail[128] = {0};
    size_t rest = n - full * 64;
    memcpy(tail, buf + full * 64, rest);
    tail[rest] = 0x80;
    size_t tb = rest + 9 <= 64 ? 1 : 2;
    uint64_t bits = (uint64_t)n * 8;
    for (int i = 0; i < 8; ++i) tail[tb * 64 - 1 - i] = (uint8_t)(bits >> (8 * i));
    v8_sha256_compress(h, tb, tail);
    for (int i = 0; i < 8; ++i) printf("%08x", h[i]);
    printf("\n");
    return 0;
}
"""


@unittest.skipUnless(shutil.which("cc"), "no host C compiler")
class TestV80Sha256(unittest.TestCase):
    def test_against_hashlib(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            drv, exe = Path(td) / "drv.c", Path(td) / "sha"
            drv.write_text(DRIVER)
            subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", str(KERNEL / "v8_0_sha256.c"),
                            str(drv), "-o", str(exe)], check=True)
            sizes = [*range(0, 301), 4095, 4096, 16384, 100_003]
            for n in sizes:
                msg = os.urandom(n)
                got = subprocess.run([str(exe)], input=msg, capture_output=True, check=True).stdout.decode().strip()
                self.assertEqual(got, hashlib.sha256(msg).hexdigest(), f"{n} bytes")


if __name__ == "__main__":
    unittest.main()
