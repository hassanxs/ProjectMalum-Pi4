#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Target-core profiles of core/kernel/inject_el1_shim.py (--cpu): the Pi 5's stays as it was, the Cortex-A72's
builds ARMv8.0 code without crypto."""
from __future__ import annotations

import shutil
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import source_tree  # noqa: E402,F401

import inject_el1_shim as m  # noqa: E402

HAVE_TOOLS = bool(shutil.which("aarch64-linux-gnu-gcc") or shutil.which("clang"))


class TestCpuProfile(unittest.TestCase):
    def tearDown(self) -> None:
        m.use_cpu("cortex-a76")

    def test_pi5_profile_unchanged(self) -> None:
        a76 = m.CPU_PROFILES["cortex-a76"]
        self.assertIs(a76["shim_cflags"], m.SHIM_CFLAGS)
        self.assertEqual((a76["slot_march"], a76["hw_crypt_march"], a76["v8_0"]), ("armv8.2-a", "armv8.5-a", False))
        self.assertIn("-mcpu=cortex-a76", m.SHIM_CFLAGS)

    def test_a72_profile(self) -> None:
        flags = m.CPU_PROFILES["cortex-a72"]["shim_cflags"]
        self.assertNotIn("-mcpu=cortex-a76", flags)
        for f in ("-mcpu=cortex-a72+nocrypto", "-DMALUM_NO_LSE", "-DMALUM_NO_PAN", "-DMALUM_NO_FP16"):
            self.assertIn(f, flags)

    def test_scan_rejects_v8_1_and_crypto(self) -> None:
        # CAS, CASP, SWP, LDADD, LDAPR, MSR PAN #1, MRS PAN, SB, AESE.
        for word in (0x88A07C41, 0x48207C82, 0xF8208041, 0xF8200041, 0xF8BFC041, 0xD500419F, 0xD5384265,
                     0xD50330FF, 0x4E284820):
            with self.assertRaises(RuntimeError, msg=f"{word:#010x}"):
                m.scan_armv8_0_only(struct.pack("<I", word), 0, "test")
        # LDAXR/STLXR, LDAR, CRC32X, NOP, RET pass.
        m.scan_armv8_0_only(struct.pack("<5I", 0xC85FFC20, 0xC8DFFC20, 0x9AC24C20, 0xD503201F, 0xD65F03C0), 0, "ok")

    @unittest.skipUnless(HAVE_TOOLS, "needs an aarch64 compiler")
    def test_a72_shim_and_slots_build(self) -> None:
        m.use_cpu("cortex-a72")
        with tempfile.TemporaryDirectory() as td:
            shim, syms = m.compile_shim(Path(td))  # scanned inside
            self.assertIn("malum_arm64e_el1_shim", syms)
            m.link_cache_support(Path(td))
            m.link_flagm_fast(Path(td), syms)
            m.link_image4_gate(Path(td))
            m.assemble_hw_crypt(Path(td))
        self.assertLess(len(shim), m.IMAGE4_GATE_VA - m.SHIM_VA)


if __name__ == "__main__":
    unittest.main()
