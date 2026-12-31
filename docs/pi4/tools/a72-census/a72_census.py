#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Count the instructions in Apple arm64(e) code that a Cortex-A72 (ARMv8.0-A, no crypto) cannot execute.

usage: a72_census.py kernel KERNELCACHE [--json OUT]
       a72_census.py cache  DYLD_SHARED_CACHE [MORE_SUBCACHES ...] [--json OUT]
       a72_census.py selftest

`kernel` reads an MH_FILESET kernelcache (extract_ipsw.py's vma2_raw.img) and scans every executable segment, with a
per-fileset-entry breakdown. `cache` reads dyld shared cache files and scans their executable mappings.

Every 32-bit word in an executable range is classified, so literal data placed among code is counted too: treat the
totals as an upper bound on reachable sites. Encodings follow the Arm A64 ISA (DDI 0602). The FP16 rows are approximate
(they recognise the main scalar and vector FP16 classes, minus the ARMv8.0 FCVT forms). Read-only.
"""
from __future__ import annotations

import argparse
import json
import struct
import sys
from pathlib import Path

import numpy as np

MH_MAGIC_64 = 0xFEEDFACF
LC_SEGMENT_64 = 0x19
LC_FILESET_ENTRY = 0x80000035
VM_PROT_EXECUTE = 4


def crm(w):
    return (w >> 8) & 0xF


# (row, A76 has it?, predicate over a uint32 numpy array) -> boolean mask.
# "A76" says whether the Pi 5 already runs it, i.e. whether upstream Malum ever had to deal with it.
def classify(w: np.ndarray) -> dict[str, np.ndarray]:
    m = {}
    lse_op = (w & 0x3F200C00) == 0x38200000              # LDADD..LDUMIN, SWP, LDAPR share this space
    o3 = (w >> 15) & 1
    opc = (w >> 12) & 7
    ldapr = (w & 0x3FFFFC00) == 0x38BFC000
    m["LSE LD<op>/ST<op> (LDADD, LDCLR, LDEOR, LDSET, LD{S,U}{MAX,MIN})"] = lse_op & (o3 == 0)
    m["LSE SWP"] = lse_op & (o3 == 1) & (opc == 0)
    m["LSE CAS (B/H/W/X, any ordering)"] = (w & 0x3FA07C00) == 0x08A07C00
    m["LSE CASP (pair)"] = (w & 0xBFA07C00) == 0x08207C00
    m["LRCPC LDAPR"] = ldapr
    m["LRCPC2 LDAPUR/STLUR (ARMv8.4)"] = (w & 0x3F200C00) == 0x19000000
    m["PAN: MSR PAN, #imm"] = (w & 0xFFFFF0FF) == 0xD500409F
    m["PAN: MRS/MSR PAN register"] = ((w & 0xFFFFFFE0) == 0xD5184260) | ((w & 0xFFFFFFE0) == 0xD5384260)
    m["UAO: MSR UAO, #imm or register"] = (((w & 0xFFFFF0FF) == 0xD500407F) | ((w & 0xFFFFFFE0) == 0xD5184280)
                                         | ((w & 0xFFFFFFE0) == 0xD5384280))
    m["SSBS: MSR SSBS, #imm"] = (w & 0xFFFFF0FF) == 0xD503403F
    m["DC CVAP / CVADP"] = ((w & 0xFFFFFFE0) == 0xD50B7C20) | ((w & 0xFFFFFFE0) == 0xD50B7D20)
    sys_c7 = (w & 0xFFF8F000) == 0xD5087000                # SYS (L = 0, op0 = 1), CRn = 7
    m["AT S1E1RP/S1E1WP (ARMv8.2)"] = sys_c7 & (crm(w) == 9) & (((w >> 16) & 7) == 0)
    m["AT (all other address translations)"] = sys_c7 & (crm(w) == 8)
    sys_c8 = (w & 0xFFF8F000) == 0xD5088000                # SYS (L = 0, op0 = 1), CRn = 8: TLBI
    m["TLBI range or outer-shareable (ARMv8.4)"] = sys_c8 & np.isin(crm(w), [1, 2, 5, 6])
    m["Crypto AES (AESE/AESD/AESMC/AESIMC)"] = (w & 0xFFFFCC00) == 0x4E284800
    m["Crypto SHA1/SHA256"] = (((w & 0xFFE08C00) == 0x5E000000) & (((w >> 12) & 7) != 7)) | (
        (w & 0xFFFE0C00) == 0x5E280800)
    m["Crypto PMULL/PMULL2 64-bit"] = (w & 0xBFE0FC00) == 0x0EE0E000
    m["Crypto SHA512/SHA3/SM3/SM4"] = (w & 0xFF000000) == 0xCE000000
    m["DotProd SDOT/UDOT"] = ((w & 0x9FE0FC00) == 0x0E809400) | ((w & 0x9FC0F400) == 0x0F80E000)
    m["RDM SQRDMLAH/SQRDMLSH"] = ((w & 0xBF20F400) == 0x2E008400) | ((w & 0xFF20F400) == 0x7E008400)
    fcvt = (w & 0xFF3E7C00) == 0x1E224000
    m["FP16 scalar (approx.)"] = ((w & 0xFFE00000) == 0x1EE00000) & ~fcvt  # ftype = 11 (half), bit 21 set
    m["FP16 vector (approx.)"] = ((w & 0x9FE0C400) == 0x0E400400) | ((w & 0x9F7E0C00) == 0x0E780800)
    m["JSCVT FJCVTZS"] = (w & 0xFFFFFC00) == 0x1E7E0000
    return m


A76_HAS = {"LSE", "LRCPC LDAPR", "PAN", "UAO", "SSBS", "DC CVAP", "AT S1E1RP", "Crypto AES", "Crypto SHA1",
           "Crypto PMULL", "DotProd", "RDM", "FP16"}


def a76_has(row: str) -> bool:
    return any(row.startswith(p) for p in A76_HAS)


def count(words: np.ndarray) -> dict[str, int]:
    return {k: int(v.sum()) for k, v in classify(words).items()}


def add(into: dict[str, int], more: dict[str, int]) -> None:
    for k, v in more.items():
        into[k] = into.get(k, 0) + v


def words_of(buf: bytes, off: int, size: int) -> np.ndarray:
    size &= ~3
    return np.frombuffer(buf, dtype="<u4", count=size // 4, offset=off)


def segments(buf: bytes, base: int):
    magic, _cpu, _sub, _ft, ncmds, _sz, _fl, _res = struct.unpack_from("<8I", buf, base)
    if magic != MH_MAGIC_64:
        raise SystemExit(f"no 64-bit Mach-O header at {base:#x}")
    off = base + 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<2I", buf, off)
        yield cmd, off
        off += cmdsize


def kernel_census(path: Path) -> dict:
    buf = path.read_bytes()
    entries = []  # (name, header file offset)
    exec_segs = []  # (segname, fileoff, filesize)
    for cmd, off in segments(buf, 0):
        if cmd == LC_SEGMENT_64:
            name = buf[off + 8:off + 24].rstrip(b"\0").decode()
            _vmaddr, _vmsize, fileoff, filesize, maxprot, initprot = struct.unpack_from("<4Q2I", buf, off + 24)
            if (initprot | maxprot) & VM_PROT_EXECUTE and filesize:
                exec_segs.append((name, fileoff, filesize))
        elif cmd == LC_FILESET_ENTRY:
            _vmaddr, fileoff, name_off = struct.unpack_from("<QQI", buf, off + 8)
            name = buf[off + name_off:buf.index(b"\0", off + name_off)].decode()
            entries.append((name, fileoff))
    total: dict[str, int] = {}
    scanned = 0
    for _name, fileoff, filesize in exec_segs:
        add(total, count(words_of(buf, fileoff, filesize)))
        scanned += filesize // 4
    per_entry = {}
    for name, hdr in entries:
        c: dict[str, int] = {}
        for cmd, off in segments(buf, hdr):
            if cmd != LC_SEGMENT_64:
                continue
            _vmaddr, _vmsize, fileoff, filesize, maxprot, initprot = struct.unpack_from("<4Q2I", buf, off + 24)
            if (initprot | maxprot) & VM_PROT_EXECUTE and filesize and fileoff + filesize <= len(buf):
                add(c, count(words_of(buf, fileoff, filesize)))
        if any(c.values()):
            per_entry[name] = c
    return {"file": str(path), "words_scanned": scanned, "exec_segments": [s[0] for s in exec_segs],
            "total": total, "per_entry": per_entry}


def cache_census(paths: list[Path]) -> dict:
    total: dict[str, int] = {}
    scanned = 0
    files = []
    for p in paths:
        buf = p.read_bytes()
        if not buf.startswith(b"dyld_v1"):
            raise SystemExit(f"{p}: not a dyld shared cache")
        map_off, map_count = struct.unpack_from("<2I", buf, 0x10)
        exec_words = 0
        for i in range(map_count):
            _addr, size, fileoff, maxprot, initprot = struct.unpack_from("<3Q2I", buf, map_off + 32 * i)
            if initprot & VM_PROT_EXECUTE and size:
                add(total, count(words_of(buf, fileoff, min(size, len(buf) - fileoff))))
                exec_words += size // 4
        scanned += exec_words
        files.append({"file": p.name, "exec_words": exec_words})
    return {"files": files, "words_scanned": scanned, "total": total}


SELFTEST = {  # encodings from llvm-mc -show-encoding (Debian 13 LLVM), 2026-12-30
    "LSE LD<op>/ST<op> (LDADD, LDCLR, LDEOR, LDSET, LD{S,U}{MAX,MIN})": [0xB8210002, 0xF8E10002],  # ldadd w; ldaddal x
    "LSE SWP": [0xB8218002],
    "LSE CAS (B/H/W/X, any ordering)": [0x88A17C02, 0xC8E1FC02],  # cas w; casal x
    "LSE CASP (pair)": [0x48207C82],  # casp x0, x1, x2, x3, [x4]
    "LRCPC LDAPR": [0xB8BFC002],
    "PAN: MSR PAN, #imm": [0xD500419F],
    "Crypto AES (AESE/AESD/AESMC/AESIMC)": [0x4E284820],
    "Crypto PMULL/PMULL2 64-bit": [0x0EE1E000],
    "JSCVT FJCVTZS": [0x1E7E0020],
    "LRCPC2 LDAPUR/STLUR (ARMv8.4)": [0x99400020],
    "PAN: MRS/MSR PAN register": [0xD5384260],
    "UAO: MSR UAO, #imm or register": [0xD500417F],
    "SSBS: MSR SSBS, #imm": [0xD503413F],
    "DC CVAP / CVADP": [0xD50B7C20],
    "AT S1E1RP/S1E1WP (ARMv8.2)": [0xD5087900],
    "TLBI range or outer-shareable (ARMv8.4)": [0xD5088220],
    "Crypto SHA1/SHA256": [0x5E024020, 0x5E280820],
    "Crypto SHA512/SHA3/SM3/SM4": [0xCE020C20],
    "DotProd SDOT/UDOT": [0x4E829420],
    "RDM SQRDMLAH/SQRDMLSH": [0x6E828420],
    "FP16 scalar (approx.)": [0x1EE22820],
    "FP16 vector (approx.)": [0x4E421420],
}
# ARMv8.0 instructions that must not be flagged: nop, ldxr, stlxr, ldxp, crc32b, pmull 8-bit, fcvt s0, h1
NOT_FLAGGED = [0xD503201F, 0x885F7C01, 0x8800FC02, 0xC87F0441, 0x1AC04022, 0x0E21E000, 0x1EE24020]


def selftest() -> int:
    bad = 0
    for row, encs in SELFTEST.items():
        got = classify(np.array(encs, dtype=np.uint32))[row]
        if not got.all():
            print(f"FAIL {row}: {[hex(e) for e, g in zip(encs, got) if not g]}")
            bad += 1
    clean = classify(np.array(NOT_FLAGGED, dtype=np.uint32))
    for row, hits in clean.items():
        if hits.any():
            print(f"FAIL false positive in {row}: {[hex(e) for e, h in zip(NOT_FLAGGED, hits) if h]}")
            bad += 1
    print("selftest", "FAILED" if bad else "passed")
    return 1 if bad else 0


def report(result: dict, top: int) -> None:
    print(f"words scanned: {result['words_scanned']:,}")
    print(f"{'instruction':<62}{'count':>12}  Pi 5 (A76) runs it natively?")
    for row, n in result["total"].items():
        print(f"{row:<62}{n:>12,}  {'yes' if a76_has(row) else 'no (upstream already handles)'}")
    if "per_entry" in result:
        lse_rows = [r for r in result["total"] if r.startswith("LSE")]
        ranked = sorted(result["per_entry"].items(), key=lambda kv: -sum(kv[1].get(r, 0) for r in lse_rows))
        print(f"\ntop {top} kernel fileset entries by LSE sites:")
        for name, c in ranked[:top]:
            print(f"  {sum(c.get(r, 0) for r in lse_rows):>8,}  {name}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["kernel", "cache", "selftest"])
    ap.add_argument("files", nargs="*", type=Path)
    ap.add_argument("--json", type=Path)
    ap.add_argument("--top", type=int, default=20)
    a = ap.parse_args()
    if a.mode == "selftest":
        return selftest()
    if not a.files:
        ap.error("give the file(s) to scan")
    result = kernel_census(a.files[0]) if a.mode == "kernel" else cache_census(a.files)
    report(result, a.top)
    if a.json:
        a.json.write_text(json.dumps(result, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
