#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Copy the dyld shared cache files out of a macOS 27 disk image, on Linux, with upstream's APFS reader.

usage: cryptex_dyld.py MALUM_REPO IMAGE OUT_DIR

IMAGE is a raw APFS container, a GPT disk with one, or a UDIF image (converted next to OUT_DIR with upstream's
dmg_to_raw.py first). Writes System/Library/dyld/dyld_shared_cache_arm64e* to OUT_DIR. Read-only on the image.
Apple's files: keep them out of any repository.

Files with APFS transparent compression are decompressed for decmpfs types 7/8 (LZVN) and 11/12 (LZFSE) through
liblzfse. Type 14 (as found in the 26B131 SystemOS cryptex) is not supported: the tool stops and says so. The
BaseSystem image (022-22150-178.dmg) uses type 8.
"""
from __future__ import annotations

import ctypes
import ctypes.util
import struct
import subprocess
import sys
from pathlib import Path

APFS_GUID = bytes.fromhex("EF57347C0000AA11AA1100306543ECAC")  # 7C3457EF-0000-11AA-AA11-00306543ECAC, on-disk order
DYLD_DIRS = ("System/Library/dyld", "System/Cryptexes/OS/System/Library/dyld")


DECMPFS, RFORK = b"com.apple.decmpfs\0", b"com.apple.ResourceFork\0"
CHUNK = 65536
_lzfse = None


def lzfse_decode(src: bytes, size: int, init_only: bool = False) -> bytes:
    global _lzfse
    if _lzfse is None:
        _lzfse = ctypes.CDLL(ctypes.util.find_library("lzfse") or "liblzfse.so.1")
        _lzfse.lzfse_decode_buffer.restype = ctypes.c_size_t
        _lzfse.lzfse_decode_buffer.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t,
                                               ctypes.c_void_p]
    if init_only:
        return b""
    out = ctypes.create_string_buffer(size + 64)
    n = _lzfse.lzfse_decode_buffer(out, size + 64, src, len(src), None)
    if n != size:
        raise SystemExit(f"liblzfse decoded {n} bytes, expected {size}")
    return out.raw[:size]


def lzvn_chunk(src: bytes, size: int) -> bytes:
    if src[:1] == b"\x06":  # stored: the rest is the plain chunk
        return src[1:1 + size]
    # liblzfse decodes raw LZVN only inside its block framing: 'bvxn', raw size, payload size, payload, 'bvx$'.
    # decmpfs chunks carry no LZVN end-of-stream opcode, so liblzfse writes every byte and then reports an error.
    # Accept the chunk only if two decodes into differently pre-filled buffers write exactly `size` identical bytes.
    payload = src + b"\x06" + b"\0" * 7
    framed = b"bvxn" + struct.pack("<II", size, len(payload)) + payload + b"bvx$"
    runs = [_decode_into(framed, size + 64, fill) for fill in (0xA5, 0x5A)]
    a, b = runs
    if a[:size] != b[:size] or a[size:] != b"\xa5" * 64 or b[size:] != b"\x5a" * 64:
        raise SystemExit("LZVN chunk did not decode to the expected size")
    return a[:size]


def _decode_into(framed: bytes, cap: int, fill: int) -> bytes:
    lzfse_decode(b"", 0, init_only=True)
    out = ctypes.create_string_buffer(bytes([fill]) * cap, cap)
    _lzfse.lzfse_decode_buffer(out, cap, framed, len(framed), None)
    return out.raw


def lzfse_chunk(src: bytes, size: int) -> bytes:
    if src[:1] == b"\xff":  # stored
        return src[1:1 + size]
    return lzfse_decode(src, size)


def decompressed(file) -> bytes:
    """Contents of a file with APFS transparent compression (decmpfs)."""
    flags, header = file.xattrs[DECMPFS]
    header = header if isinstance(header, bytes) else header.read()
    magic, kind, size = struct.unpack_from("<4sIQ", header)
    if magic != b"fpmc":
        raise SystemExit("bad decmpfs header")
    chunk = {7: lzvn_chunk, 8: lzvn_chunk, 11: lzfse_chunk, 12: lzfse_chunk}.get(kind)
    if chunk is None:
        raise SystemExit(f"decmpfs type {kind} is not supported")
    if kind in (7, 11):  # whole file in the attribute, after the 16-byte header
        return chunk(header[16:], size)
    fork = file.xattrs[RFORK][1]
    fork = fork if isinstance(fork, bytes) else fork.read()
    count = (size + CHUNK - 1) // CHUNK
    offsets = struct.unpack_from(f"<{count + 1}I", fork)
    parts = []
    for i in range(count):
        want = min(CHUNK, size - i * CHUNK)
        parts.append(chunk(fork[offsets[i]:offsets[i + 1]], want))
    return b"".join(parts)


def apfs_offset(f) -> int:
    head = f.read(4096 * 2)
    if head[32:36] == b"NXSB":
        return 0
    if head[512:520] != b"EFI PART":
        raise SystemExit("neither APFS nor GPT at the start of the image")
    entries_lba, count, size = struct.unpack_from("<QII", head, 512 + 72)
    f.seek(entries_lba * 512)
    table = f.read(count * size)
    for i in range(count):
        e = table[i * size:(i + 1) * size]
        if e[:16] == APFS_GUID:
            return struct.unpack_from("<Q", e, 32)[0] * 512
    raise SystemExit("no APFS partition in the GPT")


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    repo, image, out = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
    sys.path.insert(0, str(repo / "core/installer"))
    from apfs_files import TreePath, load  # noqa: E402
    from apfs_read import Container  # noqa: E402

    out.mkdir(parents=True, exist_ok=True)
    with image.open("rb") as f:
        tail_is_udif = (f.seek(-512, 2), f.read(4))[1] == b"koly"
    if tail_is_udif:
        raw = out.parent / (image.stem + ".raw")
        if not raw.exists():
            subprocess.run([sys.executable, str(repo / "core/kernel/dmg_to_raw.py"), str(image), str(raw)], check=True)
        image = raw

    found = 0
    with image.open("rb") as f:
        container = Container(f, apfs_offset(f))
        for volume in container.volumes:
            root = TreePath(load(volume))
            for d in DYLD_DIRS:
                folder = root / d
                if not folder.is_dir():
                    continue
                for name in sorted(folder.file().children):
                    text = name.rstrip(b"\0").decode()
                    if not text.startswith("dyld_shared_cache_arm64e"):
                        continue
                    path = folder / text
                    if not path.is_file():
                        continue
                    file = path.file()
                    data = decompressed(file) if DECMPFS in file.xattrs else file.contents()
                    (out / text).write_bytes(data)
                    found += 1
                    print(f"{str(path):70} {len(data):>14,} B")
    if not found:
        raise SystemExit("no dyld_shared_cache_arm64e files found")
    return 0


if __name__ == "__main__":
    sys.exit(main())
