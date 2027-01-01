#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Packs Apple's kernel for the Raspberry Pi 4: the image the firmware loads as initramfs at STAGE_PA, which the EL2
stub copies into place before it enters the kernel.

The image starts with a plan (struct pi4_plan in pi4_el2.c): magic, entry, boot_args, and what to copy where. Then
the trust cache, the kernel, the device tree and boot_args, each at a multiple of 64 KiB. Apple's kernel is in it, so
it must not be given to others. The steps before it (core/kernel/README.md, "The Cortex-A72"):

    python3 core/kernel/malum_xlate.py --cpu cortex-a72 --out build/work/raspberry-pi-4/vma2_arm64_a72.img
    python3 core/kernel/inject_el1_shim.py --cpu cortex-a72 --kc-in build/work/raspberry-pi-4/vma2_arm64_a72.img \\
        --kc-out build/work/raspberry-pi-4/vma2_arm64_a72_e.img
"""
from __future__ import annotations

import argparse
import os
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import pi4_boot_data as data  # noqa: E402
from extract_ipsw import unwrap_im4p  # noqa: E402  (core/kernel, on the path through pi4_boot_data)

DEVICE_TREE = Path(os.environ.get("MALUM_DOWNLOADS_DIR", "build/downloads/macos27-27.2.1-26B131")) / "DeviceTree.vma2macosap.bin"
WORK = Path("build/work/raspberry-pi-4")
PLAN, PLAN_MAGIC = struct.Struct("<IIQQ"), 0x4D344950  # "PI4M"
COPY, MOST_COPIES = struct.Struct("<QQQ"), 32
ALIGN = 0x1_0000
KERNEL_BYTES = 81_674_240  # vma2_arm64.img of 26B131


class PackError(ValueError):
    pass


def trustcache(raw: bytes | None) -> bytes:
    """The programs the kernel lets run, as iBoot passes them: a table of one list; without a RAM disk an empty list.
    As the RK3588's rk3588_pack.py does it."""
    if raw is None:
        raw = struct.pack("<I16sI", 1, bytes(16), 0)
    if raw[:1] == b"\x30":  # as it comes from Apple
        raw = unwrap_im4p(raw)
    if len(raw) < 24 or struct.unpack_from("<I", raw)[0] not in (1, 2):
        raise PackError("not a trust cache of version 1 or 2")
    return struct.pack("<II", 1, 8) + raw


def merge_trustcaches(blobs: list[bytes], extra: list[bytes] = ()) -> bytes:
    """Several of Apple's trust caches as one version-2 list, sorted by CDHash, with no launch constraints: what
    boards/raspberry-pi-5/boot/malum_pack.py --trustcaches makes for macOS on a disk (the kernel loads one list of an
    external trust cache completely, and the unsealed volume's programs would break their constraints)."""
    by_hash: dict[bytes, bytes] = {}
    first_uuid = b""
    for blob in blobs:
        raw = unwrap_im4p(blob) if blob[:1] == b"\x30" else blob
        version, count = struct.unpack_from("<I", raw)[0], struct.unpack_from("<I", raw, 20)[0]
        size = {1: 22, 2: 24}.get(version)
        if size is None or len(raw) != 24 + count * size:
            raise PackError(f"not a trust cache of version 1 or 2 ({len(raw)} bytes, version {version})")
        first_uuid = first_uuid or raw[4:20]
        for i in range(count):
            entry = raw[24 + i * size:24 + (i + 1) * size]
            by_hash.setdefault(entry[:20], entry[:22] + b"\x00\x00")
    for cdhash in extra:  # programs not from Apple: SHA-256 (hash type 2), no flags
        by_hash[cdhash] = cdhash + bytes([2, 0, 0, 0])
    entries = [by_hash[k] for k in sorted(by_hash)]
    return struct.pack("<I16sI", 2, first_uuid, len(entries)) + b"".join(entries)


def data_runs(blob: bytes, chunk: int = ALIGN) -> list[tuple[int, int]]:
    """The parts of blob that aren't whole zero chunks, as (start, end). The stub zeroes the kernel's memory before it
    copies, so zeros needn't travel: Apple's RAM disk has 40 MB of them, and the firmware's partition is small."""
    zero, runs = bytes(chunk), []
    for start in range(0, len(blob), chunk):
        if blob[start:start + chunk] == zero[:len(blob[start:start + chunk])]:
            continue
        end = min(start + chunk, len(blob))
        if runs and runs[-1][1] == start:
            runs[-1] = (runs[-1][0], end)
        else:
            runs.append((start, end))
    return runs


def make_image(kernel: bytes, stock_tree: bytes, ramdisk: bytes = b"", trusted: bytes | None = None,
               extra_args: str = "") -> bytes:
    data.check_layout(len(ramdisk))
    if len(kernel) < KERNEL_BYTES:
        raise PackError(f"the kernel has {len(kernel)} bytes, macOS 27.2.1 (26B131) at least {KERNEL_BYTES}")
    trust = trustcache(trusted)
    if data.TC_PA + len(trust) > data.KC_PA:
        raise PackError("the trust cache runs into the kernel")
    if data.KC_PA + len(kernel) > data.DT_PA:
        raise PackError("the kernel runs into the device tree")
    tree = data.device_tree(stock_tree, len(trust), len(ramdisk))
    args = data.boot_args(len(tree), len(ramdisk), extra_args)
    pieces = [(data.TC_PA, trust), (data.KC_PA, kernel), (data.DT_PA, tree), (data.BA_PA, args)]
    pieces += [(data.RD_PA + start, ramdisk[start:end]) for start, end in data_runs(ramdisk)]
    if len(pieces) > MOST_COPIES:
        raise PackError(f"{len(pieces)} pieces to copy; the stub takes {MOST_COPIES}")
    head = PLAN.size + MOST_COPIES * COPY.size
    image, copies = bytearray(ALIGN), []
    for dest, content in pieces:
        offset = len(image)
        image += content + bytes(-len(content) % ALIGN)
        copies.append(COPY.pack(dest, offset, len(content)))
    image[:head] = PLAN.pack(PLAN_MAGIC, len(copies), data.kernel_entry(), data.BA_PA) + b"".join(copies) + bytes(
        (MOST_COPIES - len(copies)) * COPY.size)
    if data.STAGE_PA + len(image) > data.STAGE_END:
        raise PackError(f"the image ({len(image):#x} bytes) doesn't fit between {data.STAGE_PA:#x} and {data.STAGE_END:#x}")
    return bytes(image)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--kernel", type=Path, default=WORK / "vma2_arm64_a72_e.img")
    ap.add_argument("--device-tree", type=Path, default=DEVICE_TREE)
    ap.add_argument("--ramdisk", type=Path, help="Apple's RAM disk, for a shell. Without it the kernel waits for a disk")
    ap.add_argument("--trustcache", type=Path, help="the RAM disk's, as Apple gives it")
    ap.add_argument("--trustcaches", default="",
                    help="for macOS on a disk: Apple's trust caches of the OS and its cryptexes, comma-separated, merged")
    ap.add_argument("--extra-cdhashes", default="",
                    help="with --trustcaches: more CDHashes (40 hex digits), comma-separated or a file of them, e.g. "
                         "the CPU Metal plug-in's CDHASHES.txt")
    ap.add_argument("--extra-args", default="", help="more boot-args")
    ap.add_argument("--out", type=Path, default=WORK / "pi4_malum.img")
    ap.add_argument("--mem-size", type=lambda v: int(v, 0), default=data.MEM_SIZE,
                    help=f"RAM for the kernel from {data.PHYS_BASE:#x} (default {data.MEM_SIZE:#x}; QEMU's raspi4b has "
                         "2 GiB: 0x3c000000)")
    args = ap.parse_args(argv)
    data.MEM_SIZE = args.mem_size
    if (args.ramdisk is None) != (args.trustcache is None):
        ap.error("--ramdisk and --trustcache belong together")
    if args.trustcaches and args.trustcache:
        ap.error("--trustcaches is for a start without the RAM disk")
    trusted = args.trustcache.read_bytes() if args.trustcache else None
    if args.trustcaches:
        listed = args.extra_cdhashes
        if listed and Path(listed).is_file():
            listed = Path(listed).read_text().replace("\n", ",")
        extra = [bytes.fromhex(h.strip()) for h in listed.split(",") if h.strip()]
        if any(len(h) != 20 for h in extra):
            ap.error("--extra-cdhashes wants CDHashes of 40 hex digits")
        trusted = merge_trustcaches([Path(f.strip()).read_bytes() for f in args.trustcaches.split(",") if f.strip()],
                                    extra)
    image = make_image(args.kernel.read_bytes(), args.device_tree.read_bytes(),
                       args.ramdisk.read_bytes() if args.ramdisk else b"", trusted, args.extra_args)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    tmp = args.out.with_name(args.out.name + ".tmp")
    tmp.write_bytes(image)
    os.replace(tmp, args.out)
    print(f"{args.out}: {len(image):,} bytes, loaded at {data.STAGE_PA:#x}; kernel entry {data.kernel_entry():#x}, "
          f"boot_args {data.BA_PA:#x}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
