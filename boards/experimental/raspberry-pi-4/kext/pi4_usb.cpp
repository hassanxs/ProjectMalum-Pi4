// SPDX-License-Identifier: MIT
/* The Pi 5's xHCI driver (drivers/rp1/xhci_rp1.cpp) for the Raspberry Pi 4's VIA VL805: one controller behind the
 * BCM2711's PCIe (pi4_pcie.cpp starts it), polled. MALUM_XHCI_VL805 there says what differs. USB disks go on to
 * drivers/rp1/usb_storage_rp1.cpp, as on the Pi 5. */

#define MALUM_XHCI_VL805 1
#include "../../../../drivers/rp1/xhci_rp1.cpp"

namespace malum::mbox {
/* The Pi 5 tells its VideoCore thermal loop about keyboard input; the Pi 4 has no such loop. */
void notify_hid_input() noexcept {}
} // namespace malum::mbox
