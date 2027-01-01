// SPDX-License-Identifier: MIT
#pragma once
/* What xhci_rp1.cpp uses instead of the RP1's facts with MALUM_XHCI_VL805: the Raspberry Pi 4's VIA VL805 behind
 * the BCM2711's PCIe (boards/experimental/raspberry-pi-4/kext/pi4_usb.cpp and pi4_pcie.cpp). It reaches RAM at
 * 0x4_0000_0000 + pa (RC_BAR2), its BAR is 4 KiB, it has no DWC3 global registers and no RP1 MSI-X line, so the
 * driver polls. Included inside namespace malum::xhci's unnamed namespace. */

inline constexpr uint64_t kRp1DmaHiMask = 0x400000000ULL; /* BCM2711 RC_BAR2: 4 GiB at PCI 0x4_0000_0000 */
inline constexpr uint32_t kNumControllers = 1u;
inline constexpr uint32_t kXhciMmioBytes = 0x1000u;
inline constexpr uint32_t kXhciMsiLines[2] = {0u, 0u}; /* not routed */

/* The VL805's CPU address once pi4_pcie.cpp has started it, 0 if it didn't come up. */
extern "C" uint64_t malum_xhci_vl805_base() noexcept;
