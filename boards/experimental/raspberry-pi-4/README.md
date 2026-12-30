# Raspberry Pi 4

Experimental, first step: our own EL2 code starts on the board and prints on the serial console. Apple's kernel does
not run here yet. The plan is in the fork's `PI4-PORTING-PLAN.md`; the parts the Pi 4 shares with the Pi 5's
GIC-400 and watchdog come from the Pi 5's code.

| | |
|---|---|
| Tried on | Raspberry Pi 4 Model B, 8 GB, Rev 1.4 (BCM2711 C0), bootloader of 17 Nov 2026 |
| Serial console | GPIO 14 (TX, pin 8) and 15 (RX, pin 10), ground on pin 6; 3.3 V, 115200 8N1. `dtoverlay=disable-bt` puts the PL011 there |
| CPU | 4 × Cortex-A72 r0p3, ARMv8.0: no 16 KiB pages, no LSE, no LRCPC, no PAN, no crypto. The firmware starts the image at EL2 |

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

On the board it starts once through `tryboot`, so the next start is the normal system again:

```bash
sudo mkdir -p /boot/firmware/malum
sudo cp pi4_probe.img /boot/firmware/malum/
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
