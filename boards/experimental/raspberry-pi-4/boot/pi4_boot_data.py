# SPDX-License-Identifier: MIT
"""Where everything goes in a Raspberry Pi 4's memory, and the Apple device tree and boot_args that say so to the kernel.

The input is DeviceTree.vma2macosap.bin of macOS 27.2.1 (26B131), which describes Apple's virtual machine. One CPU for now
(CPU 0, which the firmware starts); the second milestone adds the others. The structure follows the RK3588's
rk3588_boot_data.py; the interrupt controller and the console are described as the Raspberry Pi 5's malum_pack.py does
it, because the Pi 4 has the same GIC-400 (handled by the EL1 shim's GICv2 trampolines) and a PL011. Moving the shared
part to core/ is for later.

The Pi 4's addresses were measured on the board (PI4-PORTING-PLAN.md §5 and the M0 results).
"""
from __future__ import annotations

import os
import struct
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(REPO / "core/kernel"))
from appledt import DeviceTree, Property  # noqa: E402
from nvram import NVRAMBootSpec, empty_bank  # noqa: E402

ARM_IO = (0xFC00_0000, 0x0400_0000)  # the peripherals, to 4 GiB
UART0 = (0xFE20_1000, 0x1000)  # PL011, on GPIO 14/15 with dtoverlay=disable-bt
GICD = (0xFF84_1000, 0x1000)  # GIC-400 distributor
GICC = (0xFF84_2000, 0x2000)  # GIC-400 CPU interface
PCIE_RC = (0xFD50_0000, 0x1_0000)  # BCM2711 PCIe root complex; the VL805 USB 3 controller is behind it
VL805_INTID = 32 + 143  # its INTA: GIC SPI 143, level (bcm2711.dtsi pcie0 interrupt-map)
TIMER_HZ = 24_000_000  # the EL2 stub sets the local prescaler for it
A72_HZ = 1_800_000_000  # only what the kernel is told; the firmware sets the clock
CPUS = 4  # the EL2 stub starts CPUs 1-3 on PSCI CPU_ON (PI4_CPUS in build_pi4_el2.py must be as many)

VIRT_BASE = 0xFFFF_FE00_06F0_4000
KERNEL_ENTRY_VA = 0xFFFF_FE00_09ED_0480
# The kernel's memory starts at PHYS_BASE, the kernel in it at the same distance as VIRT_BASE has to its own address
# (the same layout as the Pi 5's and the RK3588's). Below 0x40000000 the EL2 stub has its image, its shadow MMU and
# the staging area the firmware loads into.
PHYS_BASE = 0x42F0_4000
TC_PA = PHYS_BASE
KC_PA = 0x4300_4000
DT_PA = 0x4820_0000
BA_PA = 0x4828_0000
RD_PA = 0x4840_0000
# To 0xFAF04000. The RAM below 4 GiB ends at 0xFC000000 on both the 4 GB and the 8 GB board; the shadow MMU wants the
# kernel's page tables below that too (PI4_GUEST_PT_END in pi4_shadow_mmu.h).
MEM_SIZE = 0xB800_0000
LOW_RAM_END = 0xFC00_0000
STAGE_PA = 0x1000_0000  # where the firmware loads the packed image (initramfs ... 0x10000000 in tryboot.txt)
STAGE_END = 0x2E00_0000  # below the firmware's device tree (seen at 0x2EFF1D00)

# Nodes of the virtual machine that the Pi 4 has nothing for (the Pi 5's list). iosurface-mapper's reg lands on real
# MMIO through arm-io, and the Pi 5 saw its driver silence nIRQ on every core. Without a clock chip the kernel waits
# about a minute for one and starts in 1970.
NOT_THERE = ("pcie", "aes", "avp-ctrr", "avp-rtc", "avp-sealed-registers", "gfx", "pl061-buttons", "pvpanic",
             "iosurface-mapper", "pl031-rtc")
BOOT_ARGS = "debug=0x14e serial=3 -v -noprogressonce keepsyms=1 -vm_compressor_wk_sw"
PREBOOT_UUID = b"D10C5F4D-49C2-499F-96A2-16C7463AC473\x00"  # of the APFS volume group on Apple's RAM disk


class LayoutError(ValueError):
    pass


def kernel_entry() -> int:
    return KERNEL_ENTRY_VA - VIRT_BASE + PHYS_BASE


def check_layout(ramdisk_bytes: int) -> None:
    if PHYS_BASE + MEM_SIZE > LOW_RAM_END:
        raise LayoutError(f"the kernel's memory ends at {PHYS_BASE + MEM_SIZE:#x}, after {LOW_RAM_END:#x}")
    if RD_PA + ramdisk_bytes > PHYS_BASE + MEM_SIZE:
        raise LayoutError(f"the RAM disk ends at {RD_PA + ramdisk_bytes:#x}, after the kernel's memory")


def _remove(dt: DeviceTree, path: str) -> None:
    parent = path.rsplit("/", 1)[0]
    if path in dt.children.get(parent, []):
        dt.children[parent].remove(path)
        dt.nodes.pop(path, None)
        dt.children.pop(path, None)


def device_tree(stock: bytes, trustcache_bytes: int, ramdisk_bytes: int = 0, *, board: str = "Raspberry Pi 4",
                ram: str = "LPDDR4", cpus: int = CPUS) -> bytes:
    dt = DeviceTree(stock)
    dt.resolve_placeholders()
    chosen = "/device-tree/chosen"
    dt.set_u32("/device-tree", "clock-frequency", TIMER_HZ)
    dt.set("/device-tree", "platform-name", b"vma2macos\x00")
    dt.put_u64(chosen, "dram-base", PHYS_BASE)
    dt.put_u64(chosen, "dram-size", MEM_SIZE)
    dt.put(chosen, "dram-type", ram.encode() + b"\x00")
    dt.put(chosen, "random-seed", os.urandom(256))
    dt.put(chosen, "protected-data-access", bytes(4))
    dt.put(chosen, "sepfw-load-at-boot", bytes(4))
    # Neither a Secure Enclave nor iBoot's own partition: these must be absent, 0 is not enough.
    for node, name in (("defaults", "has-xart"), ("defaults", "force-sep-nonce"), ("filesystems-props", "isc_size")):
        dt.nodes.get(f"/device-tree/{node}", {}).pop(name, None)
    bank = 0x4000
    nvram = empty_bank(NVRAMBootSpec(format="chrp-v2", bank_size=bank, bank_count=1, common_end=0x2000))
    dt.put(chosen, "nvram-proxy-data", nvram)
    # macOS removes nvram-proxy-data once it has read it; the kext's NVRAM controller starts from this copy.
    dt.put(chosen, "malum-nvram-bank", nvram)
    for name, value in (("nvram-bank-size", bank), ("nvram-bank-count", 1), ("nvram-current-bank", 0),
                        ("nvram-total-size", bank)):
        dt.put(chosen, name, struct.pack("<I", value))
    dt.set("/device-tree/memory", "reg", struct.pack("<QQ", PHYS_BASE, MEM_SIZE))
    dt.put(f"{chosen}/memory-map", "TrustCache", struct.pack("<QQ", TC_PA, trustcache_bytes))
    # The firmware's device tree, <u64 pa, u64 size>: the EL2 stub fills it in (pi4_el2.c, record_firmware_fdt), the
    # kext reads root=PARTUUID= from its /chosen bootargs (boards/raspberry-pi-5/kext/boot_device.cpp).
    dt.put(chosen, "firmware-fdt", bytes(16))
    if ramdisk_bytes:
        dt.put(chosen, "boot-ramdmg-size", struct.pack("<Q", ramdisk_bytes))
        dt.put(chosen, "boot-ramdmg-extents", struct.pack("<QQ", RD_PA, ramdisk_bytes))
        dt.put(chosen, "apfs-preboot-uuid", PREBOOT_UUID)

    product = "/device-tree/product"
    dt.set(product, "product-name", board.encode() + b"\x00")
    dt.set(product, "product-description", f"{board} running Project Malum".encode() + b"\x00")
    dt.put(product, "product-soc-name", b"Broadcom BCM2711\x00")

    keep = [f"/device-tree/cpus/cpu{i}" for i in range(cpus)]
    for path in list(dt.children["/device-tree/cpus"]):
        if path not in keep:
            _remove(dt, path)
    for i, cpu in enumerate(keep):  # MPIDR Aff0 = i; CPU 0 runs, the others wait for PSCI CPU_ON
        dt.set(cpu, "reg", struct.pack("<I", i))
        dt.set(cpu, "cpu-id", struct.pack("<I", i))
        dt.set(cpu, "state", b"running\x00" if i == 0 else b"waiting\x00")
        for name, hz in (("timebase-frequency", TIMER_HZ), ("fixed-frequency", TIMER_HZ), ("clock-frequency", A72_HZ)):
            dt.set(cpu, name, struct.pack("<Q", hz))

    # The children of arm-io count from its start, which must not be 0.
    io = "/device-tree/arm-io"
    dt.set(io, "ranges", struct.pack("<QQQ", 0, *ARM_IO))
    dt.set(f"{io}/uart0", "reg", struct.pack("<QQ", UART0[0] - ARM_IO[0], UART0[1]))
    dt.set(f"{io}/gic", "compatible", b"ARM,gicv2\x00")
    dt.set(f"{io}/gic", "reg", struct.pack("<QQQQ", GICD[0] - ARM_IO[0], GICD[1], GICC[0] - ARM_IO[0], GICC[1]))
    for name in NOT_THERE:
        _remove(dt, f"{io}/{name}")
    # The VL805's interrupt, for drivers/rp1/xhci_rp1.cpp with MALUM_XHCI_VL805: interrupt 0 of this node, level (1),
    # as the Pi 5's malum_pack.py describes its sources.
    # The screen (kext/pi4_display.cpp registers the IOMobileFramebuffer on this node's nub). IOMobileFramebuffer.framework
    # counts displays by display-subsystem nodes; without one WindowServer never opens the framebuffer.
    disp0 = f"{io}/disp0"
    dt.nodes[disp0] = {
        "name": Property("name", b"disp0\x00"),
        "device_type": Property("device_type", b"display-subsystem\x00"),
        "compatible": Property("compatible", b"malum,pi4-display\x00"),
    }
    dt.children[disp0] = []
    dt.children[io].append(disp0)
    vl805 = f"{io}/vl805-xhci"
    dt.nodes[vl805] = {
        "name": Property("name", b"vl805-xhci\x00"),
        "compatible": Property("compatible", b"malum,bcm2711-vl805\x00"),
        "reg": Property("reg", struct.pack("<QQ", PCIE_RC[0] - ARM_IO[0], PCIE_RC[1])),
        "interrupt-parent": Property("interrupt-parent", dt.get(f"{io}/gic", "AAPL,phandle")),
        "interrupts": Property("interrupts", struct.pack("<II", VL805_INTID, 1)),
    }
    dt.children[vl805] = []
    dt.children[io].append(vl805)
    _remove(dt, "/device-tree/port-virtual-1")
    # Apple Virtual Platform util storage, a VirtIO device the Pi doesn't have. With the node there DumpPanic asks for an
    # NVMe panic-log service nobody publishes and aborts on every launch; the Pi 5's malum_pack.py drops it as well.
    _remove(dt, "/device-tree/product/util")
    blob = dt.serialize()
    if len(blob) > BA_PA - DT_PA:
        raise LayoutError(f"the device tree has {len(blob)} bytes and would run into boot_args")
    return blob


def boot_args(device_tree_bytes: int, ramdisk_bytes: int = 0, extra: str = "") -> bytes:
    """struct boot_args, revision 2, version 2 (xnu, pexpert/pexpert/arm64/boot.h), without a picture on the screen."""
    line = " ".join(p for p in (BOOT_ARGS, f"cpus={CPUS}", extra.strip(), "rd=disk1s1 -s" if ramdisk_bytes else "")
                    if p).encode()
    if len(line) > 1023:
        raise LayoutError(f"{len(line)} bytes of boot-args; there is room for 1023")
    free = (RD_PA + ramdisk_bytes + 0x3F_FFFF) & ~0x3F_FFFF  # after everything that was loaded
    args = bytearray(0x1000)
    struct.pack_into("<HH", args, 0, 2, 2)
    struct.pack_into("<QQQQ", args, 8, VIRT_BASE, PHYS_BASE, MEM_SIZE, free)
    struct.pack_into("<QI", args, 0x60, VIRT_BASE + DT_PA - PHYS_BASE, device_tree_bytes)
    args[0x6C:0x6C + len(line)] = line
    struct.pack_into("<Q", args, 0x478, MEM_SIZE)
    return bytes(args)
