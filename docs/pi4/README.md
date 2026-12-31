# ProjectMalum on the Raspberry Pi 4: work in progress

> **Work in progress. Not usable yet.** This is an experimental port of [ProjectMalum](https://github.com/Cam396/ProjectMalum)
> to the Raspberry Pi 4 (BCM2711, 4 × Cortex-A72). Apple's kernel boots on the board, and from Apple's RAM disk to a root
> shell on the serial console; there is no disk, network or desktop yet. Nothing here has been offered to upstream yet; it will go there as small pull requests once it works.

## Where it stands (2027-01-01)

| | |
|---|---|
| EL2 stub on the board | Runs; GIC-400 interrupts at EL1, 24 MHz counter, restart through the watchdog |
| Shadow MMU (16 KiB guest pages on a CPU with 4 KiB) | Pumila's, ported: 26 of 26 checks on the board, incl. 300 address spaces and pool eviction |
| Kernel translation for the A72 | `malum_xlate.py --cpu cortex-a72`, `inject_el1_shim.py --cpu cortex-a72`; Pi 5 output byte-identical |
| The kernel's LSE atomics and crypto at EL1 | Emulated (`core/kernel/v8_0_*`), checked against the real instructions under qemu-aarch64 |
| Apple's kernel | **Boots to "Waiting on IOMedia" on the real Pi 4** (3 of 3 starts) and in QEMU `raspi4b`: IOKit, BSD, APFS, networking. No disk yet |
| Apple's RAM disk | **Root shell on the real Pi 4, all 4 cores**: `hw.ncpu` 4, `hw.pagesize` 16384; stress run (1,000 fork/exec, parallel 128-512 MiB checksums) clean |
| Storage, USB, network, display | Not started |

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
