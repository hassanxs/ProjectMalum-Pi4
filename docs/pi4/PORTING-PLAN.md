# Porting Project Malum to the Raspberry Pi 4 (8 GB): plan

Upstream: <https://github.com/Cam396/ProjectMalum> at `a214862` ("Orange Pi 5: a picture on HDMI at 1080p60").
Target: Raspberry Pi 4 Model B, 8 GB, BCM2711 (4x Cortex-A72 r0p3, VideoCore VI).
Written 2026-12-30. Nothing in this plan has been built or run yet.

---

## 1. The short version

Malum runs Apple's own macOS 27.2.1 kernel directly on the Pi 5. It translates Apple-only instructions ahead of
time (`core/kernel/malum_xlate.py`), emulates the rest from a small EL1 shim, and brings its own drivers and Metal
GPU driver. The Pi 5's Cortex-A76 already runs about 98% of Apple's code natively. The Pi 4's Cortex-A72 does not:

| Problem | Pi 5 (A76) | Pi 4 (A72) | Size of the job |
|---|---|---|---|
| 16 KiB pages (`ID_AA64MMFR0_EL1.TGran16`) | Yes | **No** (4 KiB and 64 KiB only) | **Blocker.** Nothing boots without a fix. |
| LSE atomics (`CAS`, `LDADD`, `SWP`, `CASP` ...) | Yes | **No** (ARMv8.0) | Large: every site needs a multi-instruction rewrite |
| `LDAPR` (`FEAT_LRCPC`) | Yes | **No** | Small: 1:1 rewrite to `LDAR` (stronger ordering, still correct) |
| `PAN` (`MSR PAN, #imm`) | Yes | **No** | Small to rewrite, but it removes a kernel security protection, which must be disclosed |
| AES / SHA / PMULL crypto instructions | Yes | **No** (BCM2711 ships without the crypto extension) | Medium: corecrypto must take its software paths |
| FP16, DotProd, RDM | Yes | No | Small: advertise 0 in the commpage, emulate stragglers in the shim |
| GPU | V3D 7.1 (VideoCore VII) | V3D 4.2 (VideoCore VI) | Large: new shader backend and kernel driver; start with a CPU framebuffer |
| I/O chip | RP1 over PCIe (Ethernet, USB, GPIO) | None: GENET Ethernet on the SoC, VL805 USB over PCIe | Large: new Ethernet and USB drivers |
| Same on both | GIC-400, PL011 UART, CYW43455 Wi-Fi/BT, VideoCore mailbox, ARM local prescaler | | Reusable |

**Verdict.** This is a research port measured in months. It is possible in principle, because the hardest problem (page
size) can be solved below the kernel, in the EL2 stub Malum already has. It will be clearly slower than a Pi 5, which
is itself already slow. The first milestone that proves the port is viable is **"Apple's kernel prints its banner
on the Pi 4's serial port"** (Milestone 2). Everything after that is driver work of the kind the Orange Pi 5 port is
already doing.

Note: one line of `docs/MACOS-27-PI5-PORTING-GUIDE.md` (step 1 of "Step-by-Step Checklist") lists the A72 as having
`TGran16 = 1`. That is wrong. The Cortex-A72 TRM gives `ID_AA64MMFR0_EL1` = `0x00001124`, where bits [23:20] = 0
mean "16 KB granule not supported". `docs/ARM64E-PI5-TRANSLATION-ARCHITECTURE.md` §2.1 has it right. It is worth an
upstream doc fix.

---

## 1a. Prior art: Pumila, macOS on a Raspberry Pi 3 (found 2026-12-30)

[msfbeast/pumila](https://github.com/msfbeast/pumila) (MIT, 884 commits, cloned read-only into `external/pumila`
at `065b68e`) is a Project Malum port to the **Raspberry Pi 3 Model B**: four Cortex-A53 cores, 1 GB. Its own guide,
`PI3_README.md`, reports the desktop, Dock, Finder, Calculator, Safari's start page, HDMI and a wired USB mouse on one
real board (runs of up to 67 minutes), and no network, sound or GPU acceleration. It is slow: about 3.5 minutes from
the kernel's start to the wallpaper on four cores. These are its author's results; we have not reproduced them.

The A53 is ARMv8.0 like our A72 and lacks the same features (16 KiB granule, LSE, LRCPC, PAN, FP16, crypto), so
Pumila has already built and tested on hardware the hardest parts of this plan:

| Problem in this plan | Pumila's answer (in `malum-xlate/pi3/` unless noted) | Use for the Pi 4 |
|---|---|---|
| 16 KiB pages (§4.1) | `shadow_mmu.c` (1,147 lines): EL2 shadow stage-1 tables (16 KiB guest on 4 KiB hardware), with **stage 2 write-protecting the guest's page tables** and emulating the trapped stores. This is option C | Adopt the proven design instead of the untried lazy option B |
| LSE atomics (§4.2) | `lse_el1.S/.c`, `lse_common.h`: trap emulation with `LDAXR`/`STLXR` (pairs for `CASP`); `lse_inline.py` rewrites the kernel's busiest atomics in place; `lib_atomics.*` replaces busy atomics in Apple's libraries in memory; a fix for `ESR_EL1` being overwritten by an atomic trap inside the exception entry (`pi3_el1_shim.py`) | Adopt. Counts from M1 tell how much more inlining the faster A72 deserves |
| `LDAPR`, `PAN`, FP16 in the shared shim | **Already in upstream**: PR [#129](https://github.com/Cam396/ProjectMalum/pull/129), merged 2026-12-30, builds the shared EL1 shim without LSE, PAN or FP16 and lets `malum_xlate.py` turn `LDAPR` into `LDAR` (`no_rcpc=True`). Our WSL2 clone (`add7cab`) contains it | Use as is |
| No AES/SHA/PMULL | `crypto_core.c`, `crypto_vregs.S`: emulates the instructions, because corecrypto uses them unconditionally. Not constant-time | Adopt; it also answers the QEMU crypto gap (Pumila patches QEMU to report `ISAR0 = 0x10000`) |
| Graphics (§4.3) | A CPU-only Metal plug-in for WindowServer (`malum-metal/cpu/`, NEON fast paths, Liquid Glass on the CPU) and a display kext that copies frames to the firmware framebuffer | Adopt for M5. The Pi 4 firmware framebuffer works the same way |
| SMP | EL2 answers PSCI `CPU_ON` with the firmware spin table at `0xd8 + 8 * cpu` | Same spin table on the Pi 4 |
| USB input | `malum-kext/usb_dwc2.cpp`, a polled DWC2 host driver | The Pi 4's USB-C port is also DWC2 (`dtoverlay=dwc2,dr_mode=host`): a quick keyboard/mouse path before the VL805 driver |
| Interrupts | `vgic_bcm2837.c`, a software GICv2, because the Pi 3 has no GIC | **Not needed**: the Pi 4 has a real GIC-400, as the Pi 5 does |
| CPU errata | `a53_errata.py` (A53 erratum 843419) | Not needed; the A72 has its own (1319367, §M0) |
| SD card | `sd_disk.c`, an EL2 driver for the Pi 3's controller | Not reusable: EMMC2 is different; start from upstream's `sdhci_bcm2712.cpp` |
| RAM | 1 GB, a 39 MiB shadow page-table pool | The Pi 4's 8 GB removes Pumila's tightest limit |

Two cautions:

- **Licence provenance.** Upstream's maintainer asked in issue [#115](https://github.com/Cam396/ProjectMalum/issues/115)
  where Pumila's hardware facts came from. Its author answered that AI tools read GPL sources (Linux, QEMU) while
  some parts were written or debugged: the SD driver, the multicore mailboxes and, during later fault debugging, page
  tables. Upstream wants those parts rewritten from plain descriptions before merging them. For a private fork this
  doesn't matter; for anything sent upstream, take those parts from upstream once they land there, or rewrite them.
- **Mac-only disk tools.** Pumila's kernel build is plain Python and `make`, but its desktop disk scripts use
  `hdiutil`/`diskutil` and need an Apple silicon Mac. On WSL2, use upstream's Linux-capable installer code for the disk
  instead, or a Mac if one is available (an older Intel Mac is enough). Decision 2026-12-30: **build on WSL2** (Debian 13
  on a 6-core PC). Upstream's installer already writes macOS 27 APFS volumes on Linux with its own tools
  (`core/installer/apfs_*.py`, `docs/INSTALL.md` "How Linux makes the volumes"), so Pumila's disk steps get ported onto
  those. A Mac stays a fallback for running Pumila's Mac-only scripts unchanged, e.g. to make a reference disk. Reading the scripts, nothing
  in them needs Apple silicon: they cross-compile for arm64 with `clang -target arm64-apple-macos15.0`, run QEMU's
  `raspi3b` emulator (pure software emulation on any host) and use the standard disk tools (`hdiutil`, `diskutil apfs`,
  `fsck_apfs`, `codesign`). Untested on Intel. The open questions are whether that Mac's macOS version handles macOS 27
  APFS volumes, and how much slower the 42-minute QEMU setup step gets. Upstream already made a complete image on an
  Intel Mac with its own installer.

Upstream is already bringing Pumila in as `boards/experimental/raspberry-pi-3/` in six reviewed steps (issue #115:
CPU-feature code, then shell, SD, USB, screen, disk scripts). Step 1 is merged. A Pi 4 board should follow the same
path and share every CPU-feature part with the Pi 3, which fits upstream's rule that core code names CPU features,
not boards.

**Effect on this plan:** M2 and M3 become porting and adapting Pumila's EL2 code to the BCM2711 (GIC-400 instead of a
software GIC, new addresses, A72 errata) rather than inventing it. M5 reuses Pumila's CPU renderer.

## 2. Rules of the upstream project that shape this plan

From `AGENTS.md` and `docs/BOARDS.md`:

- The port lives in `boards/experimental/raspberry-pi-4/`, with chip drivers in `drivers/experimental/<chip>/`.
  It is built only with `--board raspberry-pi-4 --experimental`.
- **The Pi 5's kernel must stay byte-identical** (`scripts/check_boards.py --same-kernel`). Any change in `core/`
  (for example LSE translation in `malum_xlate.py`) is a separate pull request, must be off for the Pi 5, and needs
  the full Pi 5 test from a maintainer.
- A port enters `experimental` only with a **serial log from real hardware**. Until then it lives in a fork.
- No fake success: an unsupported feature must fail visibly. Bypasses (such as dropping PAN) must be documented as
  security changes, not described as equivalent.
- New files are MIT with an SPDX line. No Apple binaries in the repo.

So the work happens in a fork, in this order: Pi 4-only code first, then small, separately reviewable core changes.

---

## 3. What you need

| Item | Why |
|---|---|
| Raspberry Pi 4 Model B, 8 GB, recent EEPROM firmware | The target |
| USB-to-serial adapter, 3.3 V (GPIO 14 TX, GPIO 15 RX, GND), 115200 8N1 | All early progress is visible only on serial |
| Linux machine (Debian 13 or Ubuntu 24.04), or WSL2 on this PC | Upstream builds on Linux or a Mac only. Windows also can't check out one file of the repo (a path that is too long under `drivers/v3d71/metal/drm-xnu/mesa-patches/`) |
| QEMU 9.0 or newer (has the `raspi4b` machine with a Cortex-A72 model) | Lets milestones 0–2 be tested without touching the board |
| `aarch64-linux-gnu` GCC/binutils, `clang`, `lld`, `llvm-objcopy`, Python 3.10+ | Same toolchain as `core/kernel/README.md` |
| macOS 27.2.1 (`26B131`) restore IPSW, fetched by upstream's tools | Source of the kernelcache. Must never be committed |
| Spare SD card, 32 GB or more; an SSD on USB later | Boot and root disk |

---

## 4. Architecture decisions

### 4.1 16 KiB pages on a 4 KiB-only CPU: an EL2 shadow MMU

Apple's kernel builds 16 KiB-granule page tables (2048 entries per table, 16 KiB leaf pages, 32 MiB L2 blocks).
The A72's MMU cannot walk them. Options:

| Option | How | Verdict |
|---|---|---|
| A. Patch Apple's `pmap` in the binary | Rewrite every place that builds or walks tables to use 4 KiB tables with 4 leaf entries per 16 KiB page | Rejected: the 16 KiB geometry is inlined all over `pmap` and the VM layer, and binary patches would be fragile and unreviewable |
| B. Shadow MMU in EL2, lazy | EL1 keeps building 16 KiB tables that the hardware never walks. EL2 builds equivalent 4 KiB-granule tables and points the real `TTBR0/1_EL1` at those | Was chosen; now only an option to try later for speed |
| C. Shadow MMU with stage-2 write protection | As B, but stage 2 (`HCR_EL2.VM = 1`) write-protects the guest's tables so every PTE write traps | **Chosen (2026-12-30)**: Pumila runs it on a real Pi 3 (§1a). Breaks upstream's "stage 2 always off" design, which an experimental board may do |

How option B works:

1. **Trap the MMU registers.** Set `HCR_EL2.TVM` so EL1 writes to `SCTLR_EL1`, `TTBR0/1_EL1`, `TCR_EL1`, `MAIR_EL1`
   and friends trap to EL2. EL2 records the guest's values and installs the shadow's: `TCR.TG0 = 4K`,
   `TG1 = 4K`, the same `T0SZ/T1SZ = 17` (47-bit VA, which 4 KiB granule supports with 4 levels), the same `TBI0`.
2. **Trap TLB maintenance.** Set `HCR_EL2.TTLB` so every `TLBI` traps. A `TLBI` means EL1 changed or removed a valid
   entry, so EL2 drops the matching shadow entries and then performs the real `TLBI`. The architecture lets EL1 make
   an invalid entry valid with no `TLBI`, so new mappings are filled in lazily (step 3).
3. **Fill on fault.** With `HCR_EL2.VM = 0`, a translation fault on the shadow tables goes to EL1, not EL2. So the
   EL1 shim gets a small hook at the start of the kernel's synchronous exception vector: on a translation or access
   flag fault it issues `HVC` "sync VA". EL2 walks the guest's 16 KiB tables for that VA. If the guest has a valid
   mapping, EL2 writes the four 4 KiB entries (or sixteen 2 MiB blocks for a 32 MiB block) and returns to retry the
   instruction. If it doesn't, the fault goes on to XNU as a real fault. Upstream already injects hooks into the
   kernel (`.text.malum_hooks`, `inject_el1_shim.py`), so this fits the existing mechanism.
4. **Attributes.** Copy AttrIndx, AP, UXN/PXN, nG, SH and AF bit for bit. Both granules use the same descriptor
   attribute fields, so only the output address and the block sizes change.
5. **ASIDs.** Keep one shadow root per guest root (per `TTBR0` value, keyed by ASID), with a bounded cache and
   eviction. 8 GB of RAM leaves room. The memory cost needs measuring.

Things that must be proven, and how:

- **The guest's own view of memory must stay 16 KiB.** User space, `vm_page_size`, `mmap` alignment and the
  shared cache all keep seeing 16 KiB, because the guest's tables are unchanged. Check with Apple's ramdisk shell:
  `sysctl hw.pagesize` must say 16384.
- **Correctness of break-before-make and of `AT` instructions.** `AT S1E1R` and similar instructions executed by EL1
  would walk the shadow, not the guest table. Find every `AT` in the kernelcache with `kc_port_census.py`, and either
  trap them (`HCR_EL2.AT` is ARMv8.4, not on A72) or rewrite them into `HVC` calls.
- **Hardware access/dirty flags.** Check whether Apple's `pmap` relies on hardware AF/DBM updates (`TCR.HA/HD`,
  ARMv8.1, absent on A72). If it does, the shadow must emulate them through the fault path.
- **Cost.** Count traps per second during boot with the existing `trap_census.cpp`. If `TLBI` traps dominate,
  batch them or have the shim send ranges instead of single pages (compare `tlb_pages.h`, which already reshapes
  range flushes for the A76).

This is the core of the port, and it is new engineering. Budget it like a small hypervisor.

### 4.2 Missing ARMv8.1–8.3 instructions: extend `malum-xlate`, Pi 4 only

`malum_xlate.py` already has the tiers this needs: in-place 1:1 rewrites (Tier 1), trampolines with a `B stub`
(Tier 2) and EL1 trap emulation (Tier 3). Additions, all gated by a new CPU profile so the Pi 5's output does not
change:

| Instruction | Rewrite |
|---|---|
| `LDAPR*` | Tier 1: 1:1 to `LDAR*` (acquire is stronger than acquire-PC, so correct) |
| `CAS*`, `CASP*`, `LDADD*`, `LDCLR*`, `LDEOR*`, `LDSET*`, `LD{S,U}{MAX,MIN}*`, `SWP*` | Tier 2: a trampoline with an `LDAXR`/`STLXR` loop (`LDAXP`/`STLXP` for `CASP`), preserving the acquire/release variant and the returned old value. Tier 3 emulation catches anything not rewritten statically, such as JIT code |
| `MSR PAN, #imm` and `MRS/MSR` of `PAN` | Tier 1 to `NOP`. **This removes PAN.** Document it as a security change, as upstream did for PAC |
| `MSR UAO` (ARMv8.2), `DC CVAP` (ARMv8.2) | Census first, then `NOP` or `DC CVAC` where semantics allow |
| FP16 / DotProd / RDM vector instructions | Advertise 0 in the commpage (`kHasFP16`, `kHasDotProd`, `kHasRDM`) so libraries pick other paths. Tier 3 emulation for any that run anyway |
| AES / SHA1 / SHA256 / PMULL | Advertise 0 (`kHasAES`, `kHasSHA1`, `kHasSHA256`), check `core/kernel/hw_crypt.S` and corecrypto's kernel paths. Tier 3 emulation is possible but slow; prefer corecrypto's own software code |

Also:

- `core/kernel/lse2_emulate.h` / `lse2_ops.S` emulate unaligned atomics with `CAS`/`CASP`. On the A72 those are
  themselves missing, so they need `LDXR`/`STXR` versions.
- The atomics are the risky part: they are in locks everywhere. Each rewrite needs the differential tests upstream
  requires (positive and negative opcode tests, and checks against QEMU or a reference decoder). `tests/lse2_qemu.c`
  is a good model.
- **First task in this area is a census, not code.** Upstream's census (§3 of the translation doc) skipped LSE and
  LRCPC because the A76 runs them. Re-run `kc_port_census.py` and a shared-cache scan for the A72 instruction set to
  get real counts for the kernel and the 27.2.1 shared cache. The counts decide whether Tier 2 is enough or JIT-like
  hot sites need more.

### 4.3 Graphics: CPU framebuffer first, V3D 4.2 later

- **Phase 1:** the firmware's framebuffer (mailbox tags, which BCM2711 shares with BCM2712; see `vc_mailbox.cpp`) and
  the software scanout path upstream already documents (`arm64/docs/recovery-software-scanout.md`,
  `display_software_frame.hpp`). The desktop will be slow, but it is a real, honest picture.
- **Phase 2 (optional, large):** a `drivers/experimental/v3d42/` kernel driver and a V3D 4.2 backend for
  `malum-air2v3d`. Mesa's V3D compiler supports both 4.2 and 7.1 (`V3D_VERSION`), and the plug-in is already built
  with `-DV3D_VERSION=71` (`drivers/v3d71/metal/flags.sh`), so part of the work is making the version a real build
  input. The HVS/HDMI display path on BCM2711 (HVS 5, HDMI 2.0 x2) also differs from BCM2712's. Treat this as its
  own project after the desktop runs.

### 4.4 Boot chain: Pi firmware + TF-A for the Pi 4

The Pi 5 boots Pi firmware, then Malum's TF-A build (`boards/raspberry-pi-5/boot/rpi5/`, PSCI, counter forced to
24 MHz), then Malum's EL2 stub, then Apple's kernel at EL1. The Pi 4 can use the same chain:

- Upstream TF-A has an `rpi4` platform with PSCI. Upstream Malum's `rpi5_setup.c` already writes the 24 MHz value
  to `RPI4_LOCAL_CONTROL_PRESCALER`, a register the BCM2711 has at the same place in its ARM local block. The Pi 4
  crystal is also 54 MHz, so `PRESCALER_24MHZ = round(2^31 * 24 / 54)` carries over. The verification against
  the 1 MHz system timer can be reused as is.
- Firmware loads `armstub8` and the kernel image from `config.txt` (`arm_64bit=1`, `enable_uart=1`, `armstub=...`,
  `kernel=...`). Keep the peripherals in low-peripheral mode (default) so the addresses in §5 apply.
- The Pi 5 kernel image places Apple's kernel at PA `0x43004000` and boot args at `0x48280000`
  (`malum_el2.c`). On the 8 GB Pi 4 that range is in the second RAM bank (`0x40000000`–`0xFBFFFFFF`), so the layout
  may carry over. Check against the firmware's `/memory` node.

---

## 5. BCM2711 address map (ARM physical, low-peripheral mode)

Taken from Linux's `bcm2711.dtsi`. **Check each one against the device tree the Pi 4 firmware actually passes**
before writing a driver; don't hard-code without that check.

| Block | Address | Pi 5 counterpart in Malum |
|---|---|---|
| Peripheral window (VC bus `0x7E000000`) | `0xFE000000` | RP1 / BCM2712 windows |
| System timer (1 MHz, `CLO` at +4) | `0xFE003000` | same block, `rpi5_setup.c` |
| VideoCore mailbox | `0xFE00B880` | `drivers/bcm2712/vc_mailbox.cpp` |
| PM / watchdog | `0xFE100000` | `watchdog_bcm2712.cpp`, `pi5_watchdog.h` |
| RNG | `0xFE104000` | — |
| GPIO | `0xFE200000` | RP1 GPIO (`header_rp1.cpp`) |
| PL011 UART0 | `0xFE201000`. **By default wired to Bluetooth**; GPIO 14/15 carry the mini UART (`0xFE215040`). Add `dtoverlay=disable-bt` to put the PL011 on GPIO 14/15 | RP1 UART0 at `0x1c00030000` (`MALUM_UART_BASE`) |
| Legacy SDHCI (Wi-Fi SDIO, GPIO 34–39) | `0xFE300000` | `sdio_bcm2712.cpp` |
| EMMC2 (SD card slot) | `0xFE340000` | `sdhci_bcm2712.cpp` |
| HVS | `0xFE400000` | `hvs_plane.hpp`, `display_bcm2712.cpp` |
| V3D 4.2 | `0xFEC00000` | `v3d71_hw.cpp` |
| HDMI0/1 and DVP | around `0xFEF00000` (verify) | `hdmi_kms_bcm2712.cpp` |
| PCIe root complex (VL805 USB 3) | `0xFD500000`; outbound window CPU `0x6_0000_0000` → PCI `0xC0000000`, 1 GiB (firmware of Sep 2026; older trees used a 64 MiB window at PCI `0xF8000000`) | `pcie_bcm2712.cpp` |
| GENET Ethernet | `0xFD580000` | `eth_rp1_macb.cpp` (different MAC) |
| ARM local block (prescaler at +0x08) | `0xFF800000` | `RPI4_LOCAL_CONTROL_PRESCALER` |
| GIC-400 distributor / CPU interface | `0xFF841000` / `0xFF842000` | `GICD_BASE 0x107fff9000` / `GICC_BASE 0x107fffa000` |

DMA limits to design in from the start:

- PCIe inbound window covers only the first 3 GB of RAM, seen from PCI at `0x4_0000_0000` + CPU address. USB (VL805)
  buffers must come from there.
- EMMC2 (SD card): only the **first 1 GiB** (bus `0xC0000000` → CPU `0`). Measured on both boards: the 8 GB board is
  C0 stepping, but its firmware still declares the 1 GiB limit, so the driver must keep to it.
- Legacy SDHCI (Wi-Fi SDIO) and the legacy DMA controller, under `/soc`: first 1 GiB only.
- GENET (`/scb`) and V3D (`/v3dbus`) reach all of RAM.
- Apple's kernel will happily hand out pages above 4 GB, so the drivers need bounce buffers or a constrained
  allocator. Upstream's `IODMACommand` usage for the Pi 5 should be checked for assumptions about full 64-bit DMA.

Other Pi 4 specifics:

- **USB:** VL805 needs its firmware loaded after PCIe link-up, through the mailbox tag `RPI_FIRMWARE_NOTIFY_XHCI_RESET`
  (`0x00030058`). After that it is a standard xHCI, so much of `xhci_rp1.cpp` / `apple_usb.cpp` may carry over.
- **Ethernet:** GENET v5 with a BCM54213PE PHY. New driver; Linux's `bcmgenet` is the reference (GPL, so read it for
  register meaning only, then write a clean-room driver, as upstream did for HDMI: `docs/CLEANROOM-HDMI.md`).
- **Wi-Fi/Bluetooth:** same CYW43455 chip. The firmware and protocol code in `drivers/cyw43455/` should carry over;
  only the SDIO host (legacy SDHCI) and the Bluetooth UART pins differ.
- **No fan, power button or RTC** on a stock Pi 4. Leave `fan_pi5`, `pwrbtn_bcm2712`, `rtc_bcm2712` out.
- **Thermal:** read the temperature through the mailbox (`mbox_protocol.hpp` already has the tag); no PMIC rails.

---

## 6. Milestones

Each milestone ends with evidence: a serial log, saved with the firmware version, `config.txt` and image hashes, as
`AGENTS.md` §4 (`malum-bmc`) asks. "QEMU" and "real Pi 4" results are always reported separately.

### M0. Ground truth (about 1 week)

- Clone on Linux or WSL2. Reproduce upstream's host checks: `scripts/check.sh`, and the Pi 5 kernel build up to
  `vma2_arm64_e.img` (`core/kernel/README.md` steps 1–3).
- On the real Pi 4, from Raspberry Pi OS: run `tools/pi4-m0-collect.sh`. Linux's `/sys/.../regs/identification/`
  only shows `MIDR`/`REVIDR`, so the script reads `ID_AA64MMFR0/1/2`, `ISAR0/1/2`, `PFR0/1`, `CTR_EL0` and
  `CNTFRQ_EL0` from a tiny kernel module at EL1, and saves the firmware's device tree (`/sys/firmware/fdt`),
  memory map, firmware versions and `dmesg`. A 4 GB Pi 4B has the same SoC and CPU as the 8 GB one, so its CPU
  data counts; only the memory map differs.
- Build host: WSL2 Debian 13 (trixie), which matches upstream's supported Linux and ships QEMU 10 with `raspi4b`.
  Ubuntu 24.04's QEMU 8.2 predates `raspi4b`.
- In QEMU `raspi4b`: confirm it refuses a 16 KiB-granule `TCR` and treats LSE and `LDAPR` as undefined, as the real
  A72 does. If QEMU is more permissive than the hardware, every later QEMU result needs a hardware re-check.
- **Done when:** a short note with real ID register values from your board, and the QEMU behaviour.

#### M0 results, 2026-12-30 (both boards; raw files in `m0/pi4-4gb/` and `m0/pi4-8gb/`)

Real Pi 4s, read at EL1 by `tools/pi4-m0-root.sh`. All four CPUs of both boards gave identical ID registers.

| Item | Measured | Meaning |
|---|---|---|
| Boards | 4 GB: Rev 1.2, `c03112` (BCM2711 B0). **8 GB (target): Rev 1.4, `d03114` (BCM2711 C0)** | Same CPU, same ID registers |
| Firmware / EEPROM | Both: firmware 14 Sep 2026 (`a8698392`). Bootloader: 4 GB 23 Sep 2026; 8 GB updated on 2026-12-30 from 8 May 2025 to **17 Nov 2026** (`fed420a1`, VL805 `000138c0`), settings unchanged. `BOOT_UART=0` | The 8 GB board is the build target and is current |
| `MIDR_EL1` | `0x410FD083` | Cortex-A72 r0p3 |
| `ID_AA64MMFR0_EL1` | `0x1124` | **`TGran16 = 0`: no 16 KiB pages. Confirmed.** 4 KiB and 64 KiB supported; 44-bit PA; 16-bit ASIDs |
| `ID_AA64MMFR1_EL1` | `0` | No hardware access/dirty flags (HAFDBS), **no PAN**, no VHE, no LOR |
| `ID_AA64MMFR2_EL1` | `0` | No UAO, no CnP, 48-bit VA max (enough for `T0SZ = 17`) |
| `ID_AA64ISAR0_EL1` | `0x10000` | **CRC32 only**: no AES, SHA1, SHA2, **no LSE atomics**, no RDM, no DotProd |
| `ID_AA64ISAR1_EL1` | `0` | **No `LDAPR` (LRCPC)**, no `DC CVAP`, no PAC, JSCVT, FCMA |
| `ID_AA64PFR0_EL1` | `0x2222` | EL0–EL3 AArch64 + AArch32; FP/SIMD without FP16; no GIC system registers (GIC-400 is memory-mapped); no RAS, no SVE |
| `CTR_EL0` | `0x8444C004` | 64-byte lines, PIPT I-cache, `IDC = DIC = 0` (explicit cache maintenance for code writes, as on the A76) |
| `CNTFRQ_EL0` | 54,000,000 | 54 MHz crystal; Malum's 24 MHz prescaler trick applies |
| Linux runs at | EL1 | |
| Linux entered at | **EL2** on all CPUs (8 GB board's boot log) | The firmware hands the kernel EL2, which Malum's EL2 stub needs |
| Memory (4 GB) | `0`–`0x3B3FFFFF`, `0x40000000`–`0xFBFFFFFF`; 76 MB to the GPU | Kernel PA `0x43004000` is inside RAM |
| Memory (8 GB) | the same two ranges plus `0x1_0000_0000`–`0x1_FFFF_FFFF` | Apple's DeviceTree must describe three RAM ranges, or the loader gives XNU one large block, as the Orange Pi 5 loader does |
| EMMC2 DMA (8 GB) | the firmware's tree still limits it to the first 1 GiB, although the chip is C0 | Design the SD driver for 1 GiB (bounce buffers) on both boards |
| CPU errata Linux applies | Spectre-v2/v3a/v4/BHB, 1742098, **1319367** (speculative `AT` across EL1/EL2 context switches) | 1319367 matters to the EL2 shadow MMU, which switches EL1 translation registers from EL2 |

Consequences for the plan:

- The 16 KiB blocker and every instruction gap in §1 are confirmed on hardware.
- **No hardware access flag:** the shadow MMU (§4.1) must emulate access-flag faults, and must find out whether
  Apple's `pmap` expects hardware AF/DBM. This is now an M1 question.
- **Serial console:** add `dtoverlay=disable-bt` to `config.txt` so the PL011 drives GPIO 14/15, as Malum's
  `serial_pl011.cpp` expects. Optionally set `BOOT_UART=1` in the EEPROM for bootloader messages.
- Device-tree corrections are in §5 (PCIe window, DMA limits, serial).
#### QEMU `raspi4b` check, 2026-12-30 (`tools/qemu-a72-check/run.sh`, QEMU 10.0.13 in WSL2 Debian 13)

A bare-metal program on QEMU's `raspi4b` with `-cpu cortex-a72`, starting at EL2, compared with the real board:

| Check | QEMU | Real Pi 4 | Same? |
|---|---|---|---|
| `MIDR`, `PFR0`, `ISAR1`, `MMFR0/1/2`, `CTR_EL0` | identical values | | Yes |
| `LDADD`, `CAS`, `LDAPR`, `MSR PAN` | undefined instruction (EC 0) | absent (ID registers) | Yes |
| 16 KiB granule: `TCR_EL2.TG0 = 16K`, MMU on | the table is walked as **4 KiB**; the `TCR` read-back keeps `TG0 = 16K` | absent (`TGran16 = 0`); behaviour with `TG0 = 16K` not measured | Consistent |
| `ID_AA64ISAR0_EL1` | `0x11120`: **AES, PMULL, SHA1, SHA2** and CRC32; `AESE` runs | `0x10000`: CRC32 only | **No** |
| `CNTFRQ_EL0` | **1 GHz** | 54 MHz | **No** |

So QEMU is a fair test bench for the shadow MMU and for the LSE/LDAPR/PAN rewrites (M2–M3). It is **not** a test for
the crypto paths: QEMU's A72 has the crypto extension the BCM2711 lacks, so corecrypto would silently use it there.
Anything that depends on missing crypto must be checked on the board, or QEMU's CPU model must be changed to clear
`ISAR0.AES/SHA1/SHA2` (a local QEMU patch, as upstream already keeps for the Pi 5 machine). Timer code must not
assume the counter frequency; the 24 MHz prescaler exists only on the real board.

#### Upstream host suite in WSL2, 2026-12-30

`scripts/check.sh` in a full clone at `~/src/ProjectMalum` in the Debian distro, upstream commit `add7cab`, ruff 0.9.6:
**PASSED** in 22m47s. Steps 1–7 passed (1,341 unit tests, 30 skipped; the Pi 5 EL2 stub and the kext cross-compile
built with `-Werror`). Step 8, the shader compiler's Mesa CTest, was skipped because `MESA_BUILD_DIR` is not set;
it only matters for the V3D work (M7). The build host is ready for M1.

Not measured yet: how the real A72 behaves when `TG0` is set to 16 KiB. The same program can run on the 8 GB board as
`kernel8.img` from a spare SD card, with `enable_uart=1` and a serial adapter.

### M1. Census (about 1–2 weeks)

- Extend `kc_port_census.py` (or a sibling tool) with an `a72` profile and count, in the 27.2.1 kernelcache and the
  shared cache: LSE by kind, `LDAPR`, `PAN`/`UAO`, `AT`, `DC CVAP`, crypto, FP16, DotProd, RDM.
- Find what Apple's `pmap` needs from the MMU beyond the granule: hardware AF/DBM, `TCR` fields, `TLBI` forms.
- **Done when:** a table of counts and a go/no-go for the Tier 2 trampoline approach. This is the cheapest point to
  stop if the numbers are hopeless.

#### M1 results, 2026-12-31: **go**

Tools: `tools/a72-census/a72_census.py` (every encoding checked against `llvm-mc`, self-test passes) and
`tools/a72-census/cryptex_dyld.py` (reads the shared cache out of Apple's images on Linux with upstream's APFS reader,
LZVN/LZFSE decompression through liblzfse). Inputs: Apple's `UniversalMac_27.2.1_26B131_Restore.ipsw`
(25,595,954,706 bytes), unpacked in WSL2 under `~/src/ProjectMalum/build/` (about 70 GB with the decrypted images).
Raw numbers: `m1/kernel.json`, `m1/recovery-cache.json`. Counts are static and an upper bound (data among code counts).

| Missing on the A72 | Kernel (`vma2`, 10.7 M words) | Recovery shared cache (261 M words) | Who handles it |
|---|---:|---:|---|
| LSE atomics: LD&lt;op&gt; / CAS / SWP / CASP | 8,950 / 12,186 / 117 / 43 = **21,296** | 363,903 / 46,538 / 5,908 / 984 = **417,333** | Pumila: trap emulation, in-place inlining of hot kernel sites, in-memory rewrite of hot library sites |
| `LDAPR` (LRCPC) | 1,049 | 57,449 | Upstream PR #129 (kernel, `no_rcpc`) and Pumila (EL0) |
| `LDAPUR`/`STLUR` (LRCPC2) | 4 | 17,707 | Upstream already emulates them for the A76 too |
| PAN / UAO | 21 / 6 | 0 | Upstream PR #129 / Pumila's `--arch armv8` |
| AES, SHA1/SHA256, PMULL | 1,949 / 224 / 188 | 6,421 / 2,254 / 900 | Pumila's crypto emulation |
| SHA512/SHA3 | 386 | 10,672 | Upstream already emulates them for the A76 too |
| FP16 scalar / vector (approx.) | 5 / 1 | 10,994 / 29,461 | Pumila's `simd_ext.c` |
| DotProd / RDM | 2 / 0 | 2,469 / 1,181 | Pumila's `simd_ext.c` |
| `AT`, range `TLBI`, `FJCVTZS` | 9, 6, 0 | 1, 0, 1,142 | Upstream already (A76) |

- **Where the kernel's atomics are:** `com.apple.kernel` 18,905, `com.apple.filesystems.apfs` 1,677, then sandbox
  141, EndpointSecurity 108, IOGPUFamily 97; 2,300 more across about 50 kexts. Hot paths are concentrated, which is
  where Pumila's in-place inlining pays off.
- **Shared cache:** the full cache is in the SystemOS cryptex (`141-12293-176.dmg`), whose files use decmpfs
  compression type 14 (likely LZBITMAP), which nothing on Linux here reads. So the census ran on the recovery
  system's cache (BaseSystem, LZVN): about 1.05 GB of code, a subset. Judging by code size the full cache has about
  2.4 times as much, so roughly a million LSE sites (an extrapolation, not a count). The full cache can be counted
  on a Mac, where macOS decompresses it, if a real number is needed.
- **Static count against dynamic use:** Pumila's `lib_atomics.txt` lists the **886** library atomic sites it found
  busy enough to rewrite in memory, out of hundreds of thousands present. The cost is in the few hot ones.
- **Every instruction kind is already handled** by upstream or Pumila; nothing new was found. The open question from
  M0, whether Apple's `pmap` needs hardware access/dirty flags, is answered in practice by Pumila running it on an
  A53, which has none, through the same kind of shadow MMU. We have not verified that ourselves.

**Verdict: go.** The instruction gap is large in count but fully covered by existing, hardware-tested techniques.
The risk moves to M2/M3: performance of the traps on a 1.5 GHz A72 and porting Pumila's EL2 to the BCM2711.

### M2. Apple's kernel prints on the Pi 4 serial port (about 2–3 months) — DONE 2027-01-01

The proof that the port can work.

1. `boards/experimental/raspberry-pi-4/`: `board.toml`, `config/config.pi4.txt`, `boot/` (TF-A `rpi4` build with
   the 24 MHz counter, a copy of the EL2 stub with BCM2711 GIC and PL011 addresses), `kext/malum_pi4_entry.cpp`
   with the bare minimum.
2. EL2 shadow MMU (§4.1), first with one CPU, kernel mappings only, then user mappings.
3. A72 profile in `malum_xlate.py` (§4.2): `LDAPR`, `PAN`, LSE trampolines and Tier 3 fallback.
4. Apple DeviceTree edits for the Pi 4 in the packer (CPU count, RAM, GIC, UART, timer at 24 MHz).
5. Test in QEMU `raspi4b` first, then on the board.

- **Done when:** XNU's version banner and a panic or "waiting for root device" on the Pi 4's UART, in 3 of 3 starts,
  with the log saved. Then a pull request to upstream can create the experimental board.

**M2 progress, 2026-12-31: first code of ours on the board.** In the WSL clone, branch `pi4/m2-el2-probe`,
`boards/experimental/raspberry-pi-4/`: an EL2 probe (`boot/pi4_probe.c`, `pi4_start.S`, `build_pi4_probe.py`),
`config/tryboot.txt` and a README. It passes on QEMU `raspi4b` and ran on the 8 GB board through `tryboot`; the log is
`m2/pi4-el2-probe-2026-12-31.log`. That meets upstream's rule for entering experimental ("something of ours has run
on the real board, and a serial log shows it"). Measured on the board:

| | Result | Effect |
|---|---|---|
| Entry | EL2, CPU 0 only (MPIDR `0x80000000`), device tree in `x0` at `0x2EFF1D00`, 57,875 bytes | Our image starts like a Linux `Image`; the device tree is there to read RAM and reserved areas from |
| Counter | `CNTFRQ_EL0` = 54 MHz; local prescaler `0x80000000` (1:1) from the firmware | |
| 24 MHz | Writing `0x38E38E39` to the prescaler **from EL2** works: it reads back, and the counter runs 2.268× slower over the same loop (54/24 = 2.25) | The rate needs no EL3 code. `CNTFRQ_EL0` can only be written at EL3, so it still reads 54 MHz: either an armstub/TF-A sets it, or Apple's DeviceTree carries the 24 MHz |
| GIC-400 | `GICD_IIDR` `0x0200143B`, `GICC_IIDR` `0x0202143B` (Arm GIC-400), 256 interrupt lines, 4 CPUs, security extensions on, `GICD_CTLR` = 1 from the firmware | Same controller as the Pi 5's; upstream's `malum_el2.c` code applies with the Pi 4's addresses |
| Watchdog | Started as the probe's first step: restarts the board 15 s later, and the next start reads `config.txt` again | Board tests need no hands: `sudo reboot '0 tryboot'`, read PuTTY's log, the board comes back |

Lessons: `tryboot.txt` must not set `os_prefix` (the firmware then also looks for the device tree in that folder, applies
no overlay, and the PL011 stays on Bluetooth's pins; the first try hung silently). QEMU's watchdog resets at once, so
the QEMU build leaves it out. The CP2102 on the laptop can drop off USB when the Pi is power-cycled: reopen PuTTY's session.

**M2 progress, 2026-12-31 (later): EL2 stub with an EL1 test, passing on the board.** `boot/pi4_el2.S`/`.c` (vectors,
EL2 settings, GIC-400 as the Pi 5 sets it, 24 MHz prescaler, PSCI version/features, SYSTEM_RESET through the
watchdog, breadcrumb) start `boot/pi4_el1_test.*` at EL1. On the 8 GB board: HVC round trips, 10 of 10 virtual
timer interrupts through the GIC-400 at EL1, counter at **24.00 MHz** (2,400,367 ticks in 100,015 µs against the
1 MHz system timer), and SYSTEM_RESET brings the board back. Log: `m2/pi4-el2-stub-2026-12-31.log`. Commits
`b75a463` and `a9cb1c3` on `pi4/m2-el2-probe` in the port's repository (github.com/hassanxs/ProjectMalum-Pi4).

**M2 progress, 2026-12-31 (later still): shadow MMU on the board.** Pumila's `shadow_mmu.c` ported as
`boot/pi4_shadow_mmu.c` with a Pi 4 layout (`pi4_shadow_mmu.h`: arena `0x01000000`–`0x0C000000`, 160 MiB pool,
stage 2 with 4 KiB pages over 0–`0xFC000000`, guest tables anywhere below that). The EL1 test, now at `0x40000000`,
uses 16 KiB tables like XNU's (T0SZ/T1SZ 17, three levels): all 12 checks pass on the 8 GB board (log
`m2/pi4-shadow-mmu-2026-12-31.log`): TGran16 offered, MMU on, 16 KiB pages, a 32 MiB block, TTBR1, a write, a changed
live entry, a translation fault (ESR `0x96000007`) for a removed page. Two fixes on the way: Pumila's stage-2 index
was masked to the first GiB; and **the A72 leaves `HPFAR_EL2` stale for stage-2 permission faults** (allowed by the
architecture, QEMU fills it), so the stub resolves the IPA with `AT S1E1R`. Without that the guest's first page-table
store looped forever on the board while QEMU passed: board runs stay necessary.

Next in M2:
1. `CNTFRQ_EL0` = 24 MHz needs EL3: a TF-A `rpi4` armstub patched like the Pi 5's `malum-24mhz.bin` (it also gives
   PSCI CPU_ON for M3), or a small armstub of our own.
2. ~~Shadow MMU under load~~ done 2026-12-31: 26 of 26 checks on the board (log
   `m2/pi4-shadow-mmu-load-2026-12-31.log`): EL0 with user and kernel-only pages; 300 address spaces under 250
   reused 8-bit ASIDs (477 shadows built, 221 evicted, 19 ms a pass); two 87.5 MiB address spaces that don't fit the
   160 MiB pool together (each evicts the other and comes back right; 52-64 ms to build one). One fix: a TTBR
   write now parks the CPU on an empty root while the new shadow is built, else a direct switch between two big
   spaces stopped with "OUT OF SHADOW PT POOL". Still untested: exclusive and LSE stores to page tables (they need
   the EL1 shim's `lse_el1` path), and SMP (M3).
3. ~~The A72 profile in `malum_xlate.py`~~ done 2026-12-31 (commit `1bf62f6`): `--cpu cortex-a72` sets `no_rcpc` and a
   new `no_pan` (MSR PAN/UAO/SSBS → NOP, MRS PAN → set, MRS UAO → clear; encodings checked with llvm-mc; 14 unit
   tests). On the 26B131 kernel: 1,049 LDAPR and 27 PAN/UAO rewritten, none left (census `m2/kernel-a72-translated.json`);
   the Pi 5 output is byte-identical with and without `--cpu cortex-a76`. Still trapping on the A72, for the EL1 shim:
   21,296 LSE, 2,361 AES/SHA1/SHA256/PMULL, 8 FP16/DotProd (SHA512/SHA3, LRCPC2 and AT are upstream's already).
4. ~~The EL1 shim for the A72~~ main part done 2026-12-31 (commits `199103b`, `0c80024`):
   `inject_el1_shim.py --cpu cortex-a72` builds the shim and slots for ARMv8.0 with a scan for forbidden encodings,
   and installs Pumila's kernel LSE and crypto handlers (`core/kernel/v8_0_*`) ahead of XNU's EL1 sync vectors in
   16 KiB at `0x…8D88000` (dead FairPlay code, where the Pi 5's kext starts: the Pi 4 kext goes above it), plus the
   fleh saved-state reads and PAC_ENABLE. Tests under qemu-aarch64: crypto against the real instructions (20,000
   cases each) and 43 LSE forms × 2,000 rounds, real vs emulated. Pi 5 output byte-identical. Fixed on the way:
   Pumila's entry lost x16 when handing a trap to XNU. Left for later: the kernel's 8 FP16/DotProd sites at EL1,
   faults inside an emulated atomic on a user address, `lse_inline` hot-site veneers (speed), EL0 extras (Pumila's
   tier-1 LDAPR/SSBS rewrites for user code, EL0 crypto/SIMD/LSE through a second slot).
5. Apple's kernel in place of the EL1 test, **done 2027-01-01 (commit `1ba6fdb`)**: `pack_pi4.py` +
   `pi4_boot_data.py` (Apple DT for the Pi 4, image loaded as `initramfs … 0x10000000`), the stub zeroes the kernel's
   memory, copies and enters XNU. **On the 8 GB board XNU boots to "Waiting on <IOMedia Apple_HFS>" in 3 of 3 starts**
   (logs `m2/pi4-xnu-iomedia-boot{1,2,3}-2027-01-01.log`), through IOKit, PSCI, BSD, AMFI, AppleCredentialManager,
   AppleVPKeyStore, Image4, networking (dlil, lo0), APFS, NFS and Apple System Policy. Same in QEMU raspi4b.
   Board-only problems found and fixed (QEMU hid all of them):
   - RAM holds what Linux left: zero the kernel's memory before copying.
   - Apple's vendor HVCs `0xC1xx…` answered with 0; the paravirtual registers at `0x400000` read as zero.
   - A WFI at EL2 doesn't wake for an interrupt routed to EL1; WFE in XNU's serial loop slept forever (now trapped,
     with the counter's event stream on).
   - **The "stall" after Image4 was idle, not a hang**: XNU idled with its next timer ~26 s ahead and the stub fed the
     15 s watchdog only on traps. Found with a stall monitor on CPU 1 (woken from the spin table at EL2). EL2 now
     idles for the kernel with WFE + `GICC_HPPIR` and feeds the watchdog meanwhile.
   - XNU's second PL011 set-up is dropped (the page is read-only in stage 2); the firmware's 115200 8N1 stays.
   - Test runs: build with `PI4_RUN_SECONDS=120` and the board restarts into Linux by itself (without it the kernel
     runs for good and the board needs a power cycle).
   Left for later: `debug=0x14a` to halve serial output, the Pi 4 kext above `0x…8D8C000`, the 24 MHz armstub (CNTFRQ
   still says 54 MHz), the 4 retries of one emulated atomic on a write-protected page table, the CPU 1 monitor's idle
   filter. **M2 is done.** M4 storage: the user's USB 3 SSD in a USB-C enclosure.

### M3. Shell from Apple's RAM disk (about 1 month) — DONE 2027-01-01

- Boot with `--ramdisk` and `--trustcache` like the Orange Pi 5 does. Bring up all 4 CPUs (PSCI from TF-A).
- Prove the shadow MMU under load: `fork`, `exec`, `mmap`, many processes. `sysctl hw.pagesize` must say 16384.
- Measure: traps per second by kind (`trap_census.cpp`), boot time, shadow memory used.
- **Done when:** a shell on serial runs commands; stress run without corruption.

**M3 progress, 2027-01-01: a shell on the board from Apple's RAM disk** (commits `4f203ba`, `b52e6a0`, `ece6f38`; log
`m3/pi4-ramdisk-shell-2027-01-01.log`). On the 8 GB Pi 4 launchd enters single-user mode about 70 s after power on and
the root shell runs commands typed on the serial console: `uname -a` (Darwin 27.2.0, `RELEASE_ARM64_VMAPPLE`),
`sysctl hw.pagesize` = 16384, `hw.memsize` = 3 GB, `ls /`. In QEMU raspi4b also a fork/exec loop. What it took:
- `extract_ipsw.py --ramdisk` (restore RAM disk `141-12288-179.dmg`, 373 MB; trust cache `141-12288-179.dmg.trustcache`).
  `pack_pi4.py --ramdisk --trustcache` leaves out the 40 MB of all-zero 64 KiB chunks (the stub zeroes memory), so the
  image is 413 MB and fits the FAT partition in place of the plain one (32 MB free left).
- **User space on ARMv8.0** (`MALUM_V8_0_EL0` in the shim, Pumila's EL0 parts): LSE atomics, AES/SHA-1/SHA-256/PMULL
  (calls `v8_crypto_exec` in the EL1 slot), FP16/DotProd/RDM (`v8_0_simd.c`, new slot `0x…8D8C000`, with the LSE helpers
  out of line), Tier 1 LDAPR → LDAR and SSBS/PAN/UAO → NOP. The A72 shim is built with `-finline-limit=20` to fit.
  The Pi 4 kext now goes above `0x…8D90000`.
- **Stale code on the board** (QEMU has no caches): XNU's `CleanPoU_DcacheRegion` (`0x…9ECD564`) is only `dsb sy; ret`
  because Apple's cores have `CTR_EL0.IDC = 1`; the A72 needs the clean before `IC IVAU`. Now a real 64-byte-line loop
  (`v8_0_cache.S`). The shim also retries an unhandled user instruction once (EL2 HVC `0x77770023`).
- Counter: exactly 24 MHz against the 1 MHz system timer, busy and idling in WFE (local timer on the crystal,
  control `0x0`); the kernel's clock matches the wall clock.
**M3 done, 2027-01-01: four CPUs and a stress run on the board** (commit `e349902`; log
`m3/pi4-smp-stress-2027-01-01.log`).
- **SMP:** XNU starts CPUs 1-3 with `ApplePSCI::enableCPUCore` → HVC PSCI `CPU_ON`; the stub wakes the core from the
  spin table, sets up EL2 and stage 2 on CPU 0's tables and enters XNU. `CPU_OFF`, `AFFINITY_INFO` too. Shadow MMU
  with `PI4_CPUS=4` (Pumila's per-CPU spaces, one translation lock), DT `cpu0-3` + `cpus=4`, shim `MALUM_V8_0_SMP`
  (user atomics naturally aligned). `hw.ncpu` = `hw.activecpu` = 4.
- **Stress, typed through a serial bridge on the laptop** (`serial-bridge.ps1`, replaces PuTTY, logs to the same file
  and sends `to-pi.txt`): 4 workers × 250 `fork`/`exec` of `/bin/echo` in 4 min 47 s; 8 parallel `dd | md5` of
  128 MiB zeros, all `fde9e081…`; 4 × 512 MiB `dd bs=256m | md5` (all `aa559b4e…`) with 4 churn workers at once.
  No panic, no lock timeout, no unhandled instruction.
- **Measured:** shell prompt ~70 s after power on. EL2 traps over ~20 min: 45.7 M, 66 % TVM sysreg writes (30.2 M),
  23 % stage-2 (10.5 M), WFE 3.2 M, HVC 2.0 M (atomics on page tables, alive), WFI 58 k; ~38 k/s average. Context
  switches (translation-register writes under TVM) are the main cost: a performance item for later.
- Left from M3 for later: SIMD emulation test (Pumila's is macOS-only), the Pi 4 kext above `0x…8D90000`, fewer TVM
  traps, 24 MHz CNTFRQ armstub, memory above 3 GB.

#### Before M4, 2027-01-01: speed, console, kext (commits `4d28429`, `ca07509`, `7896d9c`)

- **Speed** (benchmark: 200 `fork`/`exec` of `/bin/echo` from the RAM-disk shell, board): **202 s → 73 s** (2.8×).
  Found with an EL2 trap census (traps by kind with EL2's time, MSR/MRS by register) and PMU counters EL2 keeps
  (`MDCR_EL2.HPMN = 2`: cycles at EL1/EL0/EL2, undefined-instruction exceptions), and a sampler of the EL1
  emulation's sites (HVC `0x77770024`). Fixes: XNU's PAC-key `SCTLR_EL1` writes on every EL0 entry/exit skipped
  (MSR traps 4.2 M → 0.2 M); Pumila's `lse_inline` (93 kernel sites → LL/SC veneers) and `lse_fast.S` (user atomics
  in the EL0 vector); corecrypto's `AccelerateCrypto_SHA256_compress` → a C SHA-256 (it ran SHA-256 instructions, each
  emulated; code signing hashes every page). Emulated instructions per run 234 M → 19 M. Left: ~0.38 s per process
  (user+sys, CPU-bound), a long tail of kernel atomics over hundreds of sites: next would be EL2 patching hot sites
  at run time into a veneer pool (FairPlay's dead `__TEXT_EXEC` below `0x…8D00000` has room, around its constructors).
- **Console:** EL2 lines no longer interleave (a per-line lock once EL2's MMU is on).
- **Kext skeleton:** `boards/experimental/raspberry-pi-4/board.toml` (`cpu = "cortex-a72"`,
  `kext_text_at = "0xfffffe0008d90000"`, new optional board fields; the Pi 5's build unchanged) and
  `kext/pi4_entry.cpp`. On the board: `[MALUM-PI4] kext loaded; GIC-400 distributor answers (IIDR 0x0200143B)`.
- For M4: map the PCIe outbound window (`0x6_0000_0000`) in stage 2 and EL2; BCM2711 PCIe bring-up (a relative of
  the BCM2712's, `drivers/bcm2712/pcie_bcm2712.cpp`); VL805 firmware via the VideoCore mailbox; then Apple's XHCI +
  USB mass storage, or upstream's own `xhci_rp1` / `usb_storage_rp1` adapted.

### M4. Storage and USB (about 1–2 months)

- `drivers/experimental/bcm2711/`: EMMC2 SDHCI (start from `sdhci_bcm2712.cpp`; the controller family is the same,
  the base address, clocks and DMA limits are not).
- PCIe root complex + VL805 firmware reset + xHCI, keeping buffers in the first 3 GB.
- **Done when:** macOS mounts its root volume from SD or a USB SSD and reaches `launchd`; USB keyboard works.

### M5. Desktop on a CPU framebuffer (about 1–2 months)

- Firmware framebuffer through the mailbox, software scanout, IOMobileFramebuffer as the Orange Pi 5 does it.
- Daemon diet (`docs/DAEMON-DIET.md`) tuned for the slower CPU.
- **Done when:** login window and Finder at 1080p, 3 of 3 starts. Expect it to be slow.

### M6. Network (about 1 month)

- GENET + PHY driver (clean room), then CYW43455 Wi-Fi over the legacy SDHCI.
- **Done when:** DHCP, `ping`, Safari loads a page; Wi-Fi joins WPA2.

### M7 (optional). V3D 4.2 Metal

- As in §4.3, phase 2. Months on its own. Only once M5 and M6 are stable.

**Revised 2026-12-30 after finding Pumila (§1a): M2–M3 and M5 shrink a lot, because their hardest parts exist and run on
real ARMv8.0 hardware. A guess: 4–6 months to a CPU-drawn desktop with networking.** The original estimate follows.

**Total to a usable CPU-drawn desktop with networking: very roughly 8–12 months of focused work by one experienced
person.** This is an estimate, not a measurement; M1 and M2 will sharpen it.

---

## 7. Draft `board.toml`

A starting point once the drivers exist. The file names are proposals.

```toml
# The parts of Malum that make the Raspberry Pi 4's kernel. docs/BOARDS.md explains the fields.
name = "Raspberry Pi 4 Model B (8 GB)"
owner = "<your GitHub name>"
drivers = ["experimental/bcm2711", "cyw43455"]
boot = "pi-firmware"

sources = [
    "vc_mailbox_bcm2711.cpp",
    "serial_pl011.cpp",
    "sdhci_bcm2711.cpp",
    "pcie_bcm2711.cpp",
    "xhci_vl805.cpp",
    "eth_genet.cpp",
    "display_fb_bcm2711.cpp",
    "watchdog_bcm2711.cpp",
    "kext_runtime.cpp",
    "malum_pi4_entry.cpp",
]
```

Check with `scripts/check_boards.py` whether `cyw43455` can be shared as is (rule 2: a driver belongs to a chip,
and the Pi 4 has the same chip).

---

## 8. Risks

| Risk | Effect | What to do |
|---|---|---|
| The shadow MMU is too slow (too many `TLBI` or fault traps) | Unusable boot times | Measure in M3. Batch `TLBI`; hook `pmap` range flushes; fall back to option C only if correctness needs it |
| An Apple code path depends on 16 KiB hardware in a way the shadow can't hide (`AT`, `TLBI` by range, hardware AF/DBM) | Crashes or silent corruption | Found in M1 census; covered by stress tests in M3 |
| LSE rewrites get memory ordering wrong | Rare, unreproducible hangs and corruption | Differential tests per opcode and ordering variant; locking stress tests in QEMU with several CPUs |
| Removing PAN | Weaker kernel protection against user-pointer bugs | Document clearly; never call the result as secure as Apple's |
| No crypto instructions | Slow FileVault, TLS, code-signing checks | Make sure the software paths are taken; measure |
| DMA limits above 3–4 GB | Corrupted disk or USB transfers | Bounce buffers from day one; test with memory pressure |
| Apple changes the kernel (new macOS build) | Translation tables and offsets break | Pin `26B131` as upstream does |
| Upstream moves fast | Rebase pain | Keep core changes small and send them upstream early |
| Legal: macOS licence allows it only on Apple hardware | Yours to judge | Upstream's own position applies; nothing Apple goes in the repo |

---

## 9. Not in scope

- Rosetta 2 / Intel apps: depends on Apple's TSO mode and extra translation; far too slow on an A72.
- iPhone Simulator, Xcode, Minecraft: may work on a CPU framebuffer in theory, but not planned.
- Pi 4 models with less than 8 GB, Pi 400, CM4: possible later, same SoC.
- 64 KiB granule tricks: Apple's 16 KiB layout doesn't map onto it more easily than onto 4 KiB.

---

## 10. Open questions for you

1. Do you have a USB-serial adapter and a Linux machine (or will WSL2 on this PC do)?
2. Is the goal a working desktop, or the research result "macOS boots on a Pi 4"? M2–M3 alone are a real result.
3. Do you plan to send the work upstream (which means following `AGENTS.md` strictly), or keep a private fork?

## 11. Where things are in upstream (for reference)

| What | Path |
|---|---|
| Rules for contributors | `AGENTS.md`, `docs/BOARDS.md` |
| Kernel translation and the EL1 shim | `core/kernel/README.md`, `malum_xlate.py`, `malum_el1_shim.c`, `inject_el1_shim.py` |
| Instruction census and the A76/M1 comparison | `docs/ARM64E-PI5-TRANSLATION-ARCHITECTURE.md` |
| EL2 stub (where the shadow MMU goes) | `boards/raspberry-pi-5/boot/malum_el2.c`, `malum_el2.S` |
| 24 MHz counter in TF-A | `boards/raspberry-pi-5/boot/rpi5/rpi5_setup.c` |
| Unaligned-atomic emulation | `core/kernel/lse2_emulate.h`, `lse2_ops.S`, `tests/lse2_qemu.c` |
| The newest port to copy from | `boards/experimental/orange-pi-5/`, `drivers/experimental/rk3588/` |
| Pi 5 board definition | `boards/raspberry-pi-5/board.toml` |
