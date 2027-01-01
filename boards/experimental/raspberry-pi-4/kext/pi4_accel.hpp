// SPDX-License-Identifier: MIT
#pragma once
/* WindowServer's Metal device on the Raspberry Pi 4: an IOAccelerator naming Pumila's CPU plug-in (pi4_accel.cpp). */

namespace malum::pi4 {

/* Publishes it once. */
bool register_cpu_accelerator() noexcept;

} // namespace malum::pi4
