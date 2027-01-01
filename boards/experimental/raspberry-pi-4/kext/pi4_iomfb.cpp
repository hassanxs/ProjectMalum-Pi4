// SPDX-License-Identifier: MIT
/* The RK3588 boards' IOMobileFramebuffer service and its frame notices, built for the Raspberry Pi 4's screen
 * (pi4_display.cpp stands in for rk3588_display.cpp). They talk to WindowServer only, no RK3588 hardware. Included by
 * path rather than through board.toml's drivers, whose folders must not share file names (malum_platform.hpp). */

#define MALUM_IOMFB_HALF 1  /* pi4_display.cpp converts RGhA frames */
#define MALUM_IOMFB_TRACE 1 /* log the service's callers while the desktop is brought up */
#include "../../../../drivers/experimental/rk3588/rk3588_hdmi_iomfb.cpp"
#include "../../../../drivers/experimental/rk3588/rk3588_hdmi_frame.cpp"
