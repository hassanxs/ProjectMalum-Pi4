// SPDX-License-Identifier: MIT
/* The Ethernet interface stand-in of the Pi 5 (drivers/rp1/eth_registry.cpp), for the Raspberry Pi 4, which has no
 * macOS network driver. IOTimeSyncClockManager derives its clock ID from an IOEthernetInterface; without one the
 * TimeSync daemon never answers, and WindowServer waits for it forever in QuartzCore's start-up
 * (-[TSXDaemonServiceClient getSyncEntityManagerProxy], seen with `sample` on the board on 2027-01-02).
 * Included by path, like pi4_iomfb.cpp; the Pi 5's Ethernet driver supplies the two functions below there. */

#include "../../../../drivers/rp1/eth_registry.cpp"
#include "pi4_mailbox.hpp"

namespace malum::eth {

/* The board's MAC from the firmware (property tag 0x00010003, six bytes). */
bool board_mac(uint8_t out_mac[6]) noexcept {
    uint32_t words[8] = {sizeof(words), 0u, 0x00010003u, 8u, 0u, 0u, 0u, 0u};
    if (!malum::pi4::mbox_call(words, 8u) || !(words[4] & 0x80000000u)) return false;
    const auto *b = reinterpret_cast<const uint8_t *>(&words[5]);
    for (int i = 0; i < 6; ++i) out_mac[i] = b[i];
    return (b[0] | b[1] | b[2] | b[3] | b[4] | b[5]) != 0u;
}

/* No network interface: the stub's getIfnet answers none. */
void *get_ifnet() noexcept {
    return nullptr;
}

} // namespace malum::eth
