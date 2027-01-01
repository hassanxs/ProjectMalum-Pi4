// SPDX-License-Identifier: MIT
#pragma once
/* The Raspberry Pi 4's PCIe root complex (BCM2711) and the VIA VL805 USB 3 controller behind it. */

#include "vma2_kpi.hpp"

namespace malum::pi4 {

/* CPU address of the PCIe outbound window; PCI address 0xC0000000 (Linux bcm2711.dtsi). */
inline constexpr uint64_t kPcieWinCpu = 0x600000000ULL;
inline constexpr uint32_t kPcieWinPci = 0xC0000000u;
/* What the VL805 must put on the bus to reach RAM at physical address pa (RC_BAR2: 4 GiB at 0x4_0000_0000). */
inline constexpr uint64_t kPcieDmaOffset = 0x400000000ULL;

/* Resets and starts the root complex, trains the link, gives the VL805 its BAR0 at kPcieWinCpu, has the VideoCore
 * load the VL805's firmware, and logs what the xHCI reports. Returns the xHCI's CPU address, or 0. */
uint64_t bring_up_usb3() noexcept;

} // namespace malum::pi4
