// SPDX-License-Identifier: MIT
/* macOS's clock on the Raspberry Pi 4, which has no clock chip: without this macOS starts in 1969 and warns that the
 * clock is wrong. Pi OS starts macOS, and it knows the time (NTP), so it writes malum_time=<UTC seconds> into
 * malum/cmdline.txt just before `reboot '0 tryboot'` (boot/boot-macos.sh). The firmware passes that file as /chosen
 * bootargs, and the RK3588 boards' IORTC service (rtc_boot.cpp, included by path like pi4_iomfb.cpp) starts the
 * calendar from it here, in place of a chip reading. Calendar changes from macOS are not kept: there is nowhere to. */

#define MALUM_RTC_SOURCE "Pi OS (malum_time on the kernel line)"
#include "../../../../drivers/experimental/rk3588/rtc_boot.cpp"
#include "boot_device.hpp"

namespace malum::rtc {

namespace {
/* From Pi OS's reboot command to the kernel's first instruction: Pi OS stopping, then the firmware (~6 s). */
inline constexpr uint32_t kRebootSeconds = 15u;
inline constexpr char kToken[] = "malum_time=";
} // namespace

ChipTime read_chip() noexcept {
    const char *line = malum::bootdev::firmware_cmdline();
    uint64_t value = 0u;
    bool found = false;
    for (const char *p = line; p && *p; ++p) {
        if ((p != line && p[-1] != ' ') ) continue;
        uint32_t i = 0;
        while (kToken[i] && p[i] == kToken[i]) ++i;
        if (kToken[i]) continue;
        uint64_t v = 0u;
        uint32_t digits = 0;
        for (const char *d = p + i; *d >= '0' && *d <= '9' && digits < 11; ++d, ++digits) v = v * 10u + uint64_t(*d - '0');
        if (digits) {
            value = v; /* the last one wins */
            found = true;
        }
    }
    if (!found || value + kRebootSeconds > 0xFFFFFFFFull) return {ChipState::Unset, 0u, 0u};
    /* The second value + kRebootSeconds began about when the kernel started, uptime 0. */
    return {ChipState::Valid, static_cast<uint32_t>(value + kRebootSeconds), 0u};
}

bool store_chip(uint32_t) noexcept {
    return false; /* no clock chip to keep macOS's corrections in */
}

} // namespace malum::rtc
