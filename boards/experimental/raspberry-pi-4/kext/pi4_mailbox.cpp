// SPDX-License-Identifier: MIT
/* The VideoCore property mailbox on the Raspberry Pi 4 (see pi4_mailbox.hpp). */

#include "pi4_mailbox.hpp"

namespace malum::pi4 {

namespace {

/* Mailbox 0 (ARM reads) and 1 (ARM writes). */
constexpr uint64_t kMboxPa = 0xFE00B880ULL;
constexpr uint32_t kMbox0Read = 0x00u, kMbox0Status = 0x18u, kMbox1Write = 0x20u, kMbox1Status = 0x38u;
constexpr uint32_t kMboxFull = 0x80000000u, kMboxEmpty = 0x40000000u;
constexpr uint32_t kMboxPropChannel = 8u;
/* One page the kernel doesn't use (below the packed image the firmware loads at 0x10000000, above the EL2 arena),
 * below 1 GiB so the VideoCore reaches it at 0xC0000000 + pa. Mapped uncached, so no cache maintenance. */
constexpr uint64_t kMboxBufPa = 0x0C000000ULL;
constexpr uint32_t kVcBusAlias = 0xC0000000u;
constexpr uint32_t kMostWords = 256u;

MmioRegion g_mbox{}, g_buf{};
IOLock *g_lock = nullptr;

bool ready() noexcept {
    if (g_buf.valid()) return true;
    if (!g_lock) g_lock = kpi_IOLockAlloc();
    return g_lock && g_mbox.map(kMboxPa, 0x40u) && g_buf.map(kMboxBufPa, kMostWords * 4u);
}

} // namespace

bool mbox_call(uint32_t *words, uint32_t count) noexcept {
    if (!words || count < 3u || count > kMostWords || words[0] != count * 4u || !ready()) return false;
    kpi_IOLockLock(g_lock);
    for (uint32_t i = 0; i < count; ++i) g_buf.wr32(i * 4u, words[i]);
    while (!(g_mbox.rd32(kMbox0Status) & kMboxEmpty)) (void)g_mbox.rd32(kMbox0Read);
    bool sent = true;
    for (uint32_t us = 0; g_mbox.rd32(kMbox1Status) & kMboxFull; us += 10u) {
        if (us > 100000u) {
            sent = false;
            break;
        }
        udelay(10u);
    }
    bool answered = false;
    if (sent) {
        const uint32_t msg = (kVcBusAlias | static_cast<uint32_t>(kMboxBufPa)) | kMboxPropChannel;
        g_mbox.wr32(kMbox1Write, msg);
        for (uint32_t us = 0; us <= 2000000u && !answered; us += 50u) {
            if (!(g_mbox.rd32(kMbox0Status) & kMboxEmpty) && g_mbox.rd32(kMbox0Read) == msg)
                answered = true;
            else
                udelay(50u);
        }
    }
    if (answered)
        for (uint32_t i = 0; i < count; ++i) words[i] = g_buf.rd32(i * 4u);
    kpi_IOLockUnlock(g_lock);
    return answered && words[1] == 0x80000000u;
}

bool mbox_tag_u32(uint32_t tag, uint32_t value, uint32_t &answer) noexcept {
    uint32_t words[] = {9u * 4u, 0u, tag, 4u, 0u, value, 0u, 0u, 0u};
    if (!mbox_call(words, 9u)) return false;
    answer = words[5];
    return true;
}

} // namespace malum::pi4
