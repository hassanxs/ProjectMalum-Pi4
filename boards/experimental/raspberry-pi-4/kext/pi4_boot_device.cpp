// SPDX-License-Identifier: MIT
/* The Pi 5's root disk selection, unchanged: root=PARTUUID= from the firmware's device tree, whose address the Pi 4's
 * EL2 stub records in /chosen "firmware-fdt" as the Pi 5's Stage-1 does. On the Pi 4 the firmware reads the line from
 * malum/cmdline.txt (cmdline= in config/tryboot.txt). The Pi 5's other questions to that tree (RP1 USB interrupts,
 * PCIe1, the Ethernet MAC) find nothing on a Pi 4 and answer "not given". */

/* The firmware starts from the SD card (tryboot), macOS is on a USB disk. */
#define MALUM_BOOTDEV_SD_FIRMWARE_ONLY 1
#include "../../../raspberry-pi-5/kext/boot_device.cpp"
#include "netdisk.hpp"

namespace malum::netdisk {
/* The Pi 4 has no network disk (the Pi 5's is RP1 Ethernet): the root is never one. */
bool is_root() noexcept {
    return false;
}
} // namespace malum::netdisk
