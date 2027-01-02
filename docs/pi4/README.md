# ProjectMalum on the Raspberry Pi 4: work in progress

> **Work in progress.** This is an experimental port of [ProjectMalum](https://github.com/Cam396/ProjectMalum)
> to the Raspberry Pi 4 (BCM2711, 4 × Cortex-A72). **macOS 27.2.1 boots on the board from a USB SSD to the desktop**
> (2 January 2027), slowly and without network. Nothing here has been offered to upstream yet; it will go there as small
> pull requests.

## The desktop (2027-01-02)

![macOS 27.2.1 desktop on a Raspberry Pi 4: Golden Gate wallpaper, menu bar and Dock](desktop-2027-01-02.jpg)

On a Raspberry Pi 4 Model B 8 GB with a 120 GB SSD on USB 3 and a 1080p monitor: the Apple logo and progress bar,
automatic login, then the desktop with the wallpaper, menu bar and Dock. Finder opens and browses, the Applications
launcher finds apps, right-click menus and tooltips work, typing and clicks arrive, the clock shows the date, and
Shut Down from the Apple menu unmounts everything and stops the board. What it took on top of the RAM-disk shell:

| | |
|---|---|
| USB 3 (VL805 behind the BCM2711's PCIe) | The Pi 5's xHCI driver with a VL805 variant: USB disks, nested hubs, HID keyboards and mice |
| Screen | The VideoCore firmware's framebuffer (mailbox), 1920×1080; the RK3588 boards' IOMobileFramebuffer service, converting WindowServer's half-float frames on the CPU; software pointer |
| Metal | Pumila's CPU Metal plug-in, behind an IOAccelerator service; WindowServer needs a Metal device |
| WindowServer's start | Waited forever on the TimeSync daemon, which needs an Ethernet interface: the Pi 5's stand-in interface is registered |
| Keyboard and mouse | Eight queued transfers per HID endpoint, so key presses and clicks aren't lost while the system is busy |
| Clock | No clock chip: Pi OS passes the time on the kernel line when it starts macOS (`boot/boot-macos.sh`) |

Not yet: speed (about 0.18 s to convert each full frame; background services left on), network (Wi-Fi and Ethernet),
About This Mac, the picture fitting the screen edge to edge, and the setup-assistant skip inside the installer.

## Before the desktop (2027-01-01)

| | |
|---|---|
| EL2 stub on the board | Runs; GIC-400 interrupts at EL1, 24 MHz counter, restart through the watchdog |
| Shadow MMU (16 KiB guest pages on a CPU with 4 KiB) | Pumila's, ported: 26 of 26 checks on the board, incl. 300 address spaces and pool eviction |
| Kernel translation for the A72 | `malum_xlate.py --cpu cortex-a72`, `inject_el1_shim.py --cpu cortex-a72`; Pi 5 output byte-identical |
| The kernel's LSE atomics and crypto at EL1 | Emulated (`core/kernel/v8_0_*`), checked against the real instructions under qemu-aarch64 |
| Apple's kernel | **Boots to "Waiting on IOMedia" on the real Pi 4** (3 of 3 starts) and in QEMU `raspi4b`: IOKit, BSD, APFS, networking. No disk yet |
| Apple's RAM disk | **Root shell on the real Pi 4, all 4 cores**: `hw.ncpu` 4, `hw.pagesize` 16384; stress run (1,000 fork/exec, parallel 128-512 MiB checksums) clean |
| Storage, USB, display | Done on 2027-01-01/02: see above |
| Network | Not started |

The details, the decisions and every measurement are in [PORTING-PLAN.md](PORTING-PLAN.md); the code is in
[`boards/experimental/raspberry-pi-4/`](../../boards/experimental/raspberry-pi-4/README.md).

## What is in this folder

| | |
|---|---|
| `PORTING-PLAN.md` | The plan: hardware facts, the milestones and their results |
| `results/m0/` | Measured on two Pi 4 boards: ID registers, memory map |
| `results/m1/`, `results/m2/kernel-a72-translated.json` | Instruction census of macOS 27.2.1's kernel and recovery shared cache, before and after translation |
| `results/m2/*.log` | Serial logs of the board runs (local addresses and device identifiers removed) |
| `tools/` | The M0 collection scripts, the QEMU raspi4b check, the instruction census |
| `tools/serial-bridge.ps1` | Windows serial bridge used instead of PuTTY: shows and logs the console, sends queued commands |
| `serial-wiring.jpg` | How the 3.3 V USB serial adapter is wired (pins 6, 8, 10) |

## What it builds on

- [ProjectMalum](https://github.com/Cam396/ProjectMalum) (MIT), on which this branch is based.
- [Pumila](https://github.com/msfbeast/pumila) (MIT), the Raspberry Pi 3 port: the shadow MMU and the LSE and crypto
  emulation come from it. Its author notes that some of its parts were written with GPL sources open; upstream asked for
  such parts to be rewritten before a merge, so they stay here until that is settled.

## Not included

None of Apple's files: no IPSW, kernel, device tree or disk image. Building needs them from Apple, as upstream's
`core/kernel/README.md` explains, and what is built from them must not be shared.
