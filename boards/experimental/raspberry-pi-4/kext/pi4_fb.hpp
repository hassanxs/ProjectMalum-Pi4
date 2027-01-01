// SPDX-License-Identifier: MIT
#pragma once
/* The Raspberry Pi 4's firmware framebuffer: memory the VideoCore shows on HDMI, allocated through the mailbox.
 * macOS's screen on the Pi 4 is drawn by the CPU into it (no GPU driver). */

#include "vma2_kpi.hpp"

namespace malum::pi4 {

struct Framebuffer {
    uint64_t pa;     /* ARM physical address */
    uint32_t bytes;  /* of the whole buffer */
    uint32_t width, height;
    uint32_t pitch;  /* bytes per row */
};

/* Asks the firmware for a width x height, 32 bits per pixel (BGRA in memory) framebuffer. False if it refused, for
 * example with no display and no hdmi_force_hotplug in config.txt. */
bool alloc_framebuffer(uint32_t width, uint32_t height, Framebuffer &out) noexcept;

/* The framebuffer alloc_framebuffer() last returned, or one of zeros. */
const Framebuffer &framebuffer() noexcept;

} // namespace malum::pi4
