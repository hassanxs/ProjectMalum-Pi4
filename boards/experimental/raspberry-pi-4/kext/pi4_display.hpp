// SPDX-License-Identifier: MIT
#pragma once
/* macOS's screen on the Raspberry Pi 4: an IOMobileFramebuffer on the firmware framebuffer (pi4_display.cpp). */

namespace malum::pi4 {

/* After alloc_framebuffer() gave a 1920x1080 buffer: publishes the IOMobileFramebuffer on /arm-io/disp0. */
bool start_display() noexcept;

} // namespace malum::pi4
