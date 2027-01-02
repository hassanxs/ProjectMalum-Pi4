# Raspberry Pi 4

Experimental. macOS 27.2.1 boots on the board under our EL2 stub from a USB SSD to the desktop (2027-01-02):
Finder, USB keyboard and mouse, a CPU-drawn 1080p screen through the firmware's framebuffer; slow, no network yet
(status: [docs/pi4](../../../docs/pi4/README.md)). Board test
runs: build the stub with `PI4_RUN_SECONDS=120 python3 boot/build_pi4_el2.py`, so the board restarts into its normal
system by itself. The plan is in the fork's `PI4-PORTING-PLAN.md`; the parts the Pi 4 shares with the Pi 5's
GIC-400 and watchdog come from the Pi 5's code.

| | |
|---|---|
| Tried on | Raspberry Pi 4 Model B, 8 GB, Rev 1.4 (BCM2711 C0), bootloader of 17 Nov 2026 |
| Serial console | GPIO 14 (TX, pin 8) and 15 (RX, pin 10), ground on pin 6; 3.3 V, 115200 8N1. `dtoverlay=disable-bt` puts the PL011 there |
| CPU | 4 × Cortex-A72 r0p3, ARMv8.0: no 16 KiB pages, no LSE, no LRCPC, no PAN, no crypto. The firmware starts the image at EL2 |

## Building the kernel

From the repository root, after `core/kernel/extract_ipsw.py` (add `--ramdisk` for Apple's RAM disk):

```bash
W=build/work/raspberry-pi-4
python3 core/kernel/malum_xlate.py --cpu cortex-a72 --out $W/vma2_arm64_a72.img
python3 core/kernel/inject_el1_shim.py --cpu cortex-a72 --kc-in $W/vma2_arm64_a72.img --kc-out $W/vma2_arm64_a72_e.img \
    --work-dir $W/shim
python3 core/kext/build_malum_kext.py --board raspberry-pi-4 --experimental \
    --kc-ref build/downloads/macos27-27.2.1-26B131/kernelcache.release.vma2.macho \
    --kc-in $W/vma2_arm64_a72_e.img --kc-out $W/vma2_arm64_a72_k.img --build-dir $W/kext
python3 boards/experimental/raspberry-pi-4/boot/pack_pi4.py --kernel $W/vma2_arm64_a72_k.img \
    --ramdisk build/work/ramdisk_gpt.raw --trustcache build/macos27-rootfs/141-12288-179.dmg.trustcache
PI4_RUN_SECONDS=300 python3 boards/experimental/raspberry-pi-4/boot/build_pi4_el2.py
```

Copy `pi4_el2.img` and `pi4_malum.img` to `/boot/firmware/malum/` and start once with `sudo reboot '0 tryboot'`
(`config/tryboot.txt`). The kext (`board.toml`, `kext/pi4_entry.cpp`) checks the GIC-400, then `kext/pi4_pcie.cpp` starts
the BCM2711's PCIe link, gives the VL805 USB 3 controller its BAR0 at `0x6_0000_0000` (the stub maps that 1 GiB
window as device memory in stage 2), has the VideoCore load the VL805's firmware and logs the xHCI's ports
(`docs/pi4/results/m4/`). On top of it run the Pi 5's xHCI and USB-storage drivers (`kext/pi4_usb.cpp`) and its
root selection (`kext/pi4_boot_device.cpp`): with `root=PARTUUID=` in `malum/cmdline.txt`, macOS starts from a USB
disk made by `./malum-install --out`. Pack that kernel without `--ramdisk` and with `--trustcaches` (the OS's six,
from `build/macos27-rootfs/`). Its code starts at `0xfffffe0008d90000`, after the ARMv8.0 handlers' slots.

## The EL2 stub

`boot/pi4_el2.S` and `pi4_el2.c` are the start of what Apple's kernel will run under: exception vectors, the CPU's
EL2 settings, the GIC-400 as the Pi 5's stub sets it, the local prescaler for 24 MHz, and answers to HVC and SMC
(PSCI version and features, SYSTEM_RESET through the watchdog, SYSTEM_OFF, Malum's breadcrumb). Apple's kernel can't
run on the A72 before the shadow MMU exists, so for now the stub starts a test at EL1 (`boot/pi4_el1_test.*`): HVC
calls, ten interrupts of the virtual timer through the GIC-400, the counter's rate against the chip's 1 MHz system
timer, and a restart through PSCI SYSTEM_RESET.

```bash
python3 boards/experimental/raspberry-pi-4/boot/build_pi4_el2.py --qemu
```

builds `build/work/raspberry-pi-4/pi4_el2.img`; `config/tryboot.txt` starts it from `malum/` as below. On the 8 GB
board (2026-12-31) the test passed: 10 of 10 interrupts, the counter at 24.00 MHz (2,400,367 ticks in 100,015 µs),
and SYSTEM_RESET brought the board back into its normal system. `CNTFRQ_EL0` still says 54 MHz: only EL3 can set it,
which the firmware's armstub doesn't.

## The shadow MMU

Apple's kernel uses 16 KiB pages; the A72 walks only 4 KiB and 64 KiB tables. `boot/pi4_shadow_mmu.c` is Pumila's
shadow MMU for the Pi 3 (github.com/msfbeast/pumila, `malum-xlate/pi3/shadow_mmu.c` at `065b68e`, MIT) with the
Pi 4's memory layout (`pi4_shadow_mmu.h`). The stub turns stage 2 on, traps the guest's translation registers, TLB
maintenance and ID registers, keeps 4 KiB copies of its 16 KiB tables in a 160 MiB pool at `0x02000000`, and
write-protects the guest's tables in stage 2 so each change to them reaches the copies. The EL1 test now runs at
`0x40000000`, where Apple's kernel will, and checks it: `ID_AA64MMFR0_EL1` offers 16 KiB pages, tables like the
kernel's (47 bits, three levels) turn the MMU on, reads through 16 KiB pages, a 32 MiB block and a TTBR1 page, a
changed live entry, and a translation fault for a removed page. On the 8 GB board (2026-12-31) all 12 checks pass.

The test then loads it:

| | Checks | On the 8 GB board |
|---|---|---|
| EL0 | code runs at EL0 from a user page, reads and writes a user page, faults on a kernel-only page, returns by SVC | permission fault `0x9200000F` as expected |
| 300 address spaces | each its own page, 8-bit ASIDs reused with `TLBI ASIDE1IS`, three passes in different orders; more spaces than the 256 root slots | 477 shadows built, 221 evicted; 19 ms a pass |
| Two big address spaces | 1,400 tables each, about 22,400 shadow pages (87.5 MiB) each; together more than the 160 MiB pool | each evicts the other and comes back right; 52-64 ms to build one |

All 26 checks pass on QEMU and on the board (2026-12-31). The stub refills the watchdog on each HVC and answers HVC
`0x77770021` with the shadow MMU's counters.

Three things differ from the Pi 3:

- The Pi 3 kept everything in its one GiB and masked the stage-2 index to 9 bits; here the guest's tables may lie
  anywhere below `0xFC000000`.
- For a stage-2 permission fault on an ordinary access the A72 leaves `HPFAR_EL2` stale (the architecture allows
  that; QEMU fills it in). The first run on the board looped on the guest's first store to a page table. The stub
  now finds the address with `AT S1E1R` on `FAR_EL2` (`s2_fault_hpfar()` in `pi4_el2.c`).
- A TTBR write points the CPU at an empty root while the new shadow is built. The shadow MMU never frees the tables
  the CPU holds, so switching straight from one big address space to another that didn't fit beside it stopped
  with "OUT OF SHADOW PT POOL" (found by the load test, in QEMU and the same on the board).

Pumila's notes say some of its page-table debugging was done with GPL sources open, and upstream asked for such
parts to be rewritten before a merge. This file stays in the fork until that is settled.

## The EL2 probe

`boot/pi4_probe.c` runs where the EL2 stub will run and prints what that stub relies on: the exception level, the CPU,
the device tree from the firmware, the counter and the local prescaler for 24 MHz, and the GIC-400's ID registers at
`0xFF841000`/`0xFF842000`. Its first step starts the watchdog, which restarts the board 15 seconds later, also if
the probe hangs. It holds none of Apple's files.

```bash
python3 boards/experimental/raspberry-pi-4/boot/build_pi4_probe.py --qemu
```

builds `build/work/raspberry-pi-4/pi4_probe.img` for the board and runs a variant without the watchdog on QEMU's
`raspi4b` (QEMU's watchdog resets at once).

On the board an image starts once through `tryboot`, so the next start is the normal system again. `tryboot.txt`
names `pi4_el2.img`; for the probe, change its `kernel=` line to `malum/pi4_probe.img`.

```bash
sudo mkdir -p /boot/firmware/malum
sudo cp pi4_el2.img /boot/firmware/malum/
sudo cp boards/experimental/raspberry-pi-4/config/tryboot.txt /boot/firmware/tryboot.txt
sudo reboot '0 tryboot'
```

The console then shows `[PI4-EL2]` lines and, about 15 seconds after the start, the board's normal start. If the
board doesn't come back, switch it off and on: that also starts the normal system.

`tryboot.txt` must not set `os_prefix`: the firmware then looks for the device tree in that folder as well, applies
no overlay without it, and the PL011 stays on Bluetooth's pins. The first try on the board went that way.

## Where the details come from

| What | From |
|---|---|
| Addresses of the PL011, the GIC-400, the local peripherals and the power manager | Measured on the board (`/proc/iomem` and the live device tree, M0 in the plan) |
| GIC-400 and PL011 registers, EL2 | General knowledge of Arm's architecture, as in the Pi 5's `malum_el2.c` |
| The watchdog's registers and numbers | The BCM2712's, in `drivers/bcm2712/watchdog_bcm2712.hpp`, which names their sources (TF-A, BSD-3-Clause; FreeBSD, BSD-2-Clause). The Pi 4 has the same block at `0xFE100000` |
| The prescaler for 24 MHz | 54 MHz crystal × prescaler / 2³¹, the same arithmetic as the Pi 5's `rpi5/malum-24mhz.bin` |

Claude wrote these files. No GPL source was opened for them.
