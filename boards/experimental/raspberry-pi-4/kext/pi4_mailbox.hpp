// SPDX-License-Identifier: MIT
#pragma once
/* The Raspberry Pi 4's VideoCore property mailbox (bcm2711.dtsi mailbox@7e00b880), for the firmware's services:
 * the VL805's firmware (pi4_pcie.cpp) and the framebuffer (pi4_fb.cpp). Calls are serialized by a lock of their own. */

#include "vma2_kpi.hpp"

namespace malum::pi4 {

/* One property-interface call. words[0] is the buffer's size in bytes (count * 4), words[1] 0, then the tags and a
 * closing 0 tag, as the firmware wiki's "Mailbox property interface" describes. The firmware's answer replaces
 * words. True if it answered with success (words[1] == 0x80000000). At most 256 words. */
bool mbox_call(uint32_t *words, uint32_t count) noexcept;

/* One tag with one 32-bit value in and the first 32-bit value of the answer out. */
bool mbox_tag_u32(uint32_t tag, uint32_t value, uint32_t &answer) noexcept;

} // namespace malum::pi4
