// SPDX-License-Identifier: MIT
/* The Raspberry Pi 4's firmware framebuffer (see pi4_fb.hpp). The tags and their order are those of
 * drivers/bcm2712/vc_mailbox.cpp alloc_framebuffer(), which the Pi 4's firmware answers the same way. */

#include "pi4_fb.hpp"
#include "pi4_mailbox.hpp"

namespace malum::pi4 {

namespace {

constexpr uint32_t kTagSetPhysicalWh = 0x00048003u, kTagSetVirtualWh = 0x00048004u, kTagSetDepth = 0x00048005u;
constexpr uint32_t kTagSetPixelOrder = 0x00048006u, kTagAllocate = 0x00040001u, kTagGetPitch = 0x00040008u;
constexpr uint32_t kPixelOrderBgr = 0u; /* BGRA bytes in memory, like macOS's 'BGRA' surfaces */

Framebuffer g_fb{};

} // namespace

bool alloc_framebuffer(uint32_t width, uint32_t height, Framebuffer &out) noexcept {
    out = {};
    uint32_t w[] = {
        0u, 0u,
        kTagSetPhysicalWh, 8u, 8u, width, height, /* 2..6 */
        kTagSetVirtualWh, 8u, 8u, width, height,  /* 7..11 */
        kTagSetDepth, 4u, 4u, 32u,                /* 12..15 */
        kTagSetPixelOrder, 4u, 4u, kPixelOrderBgr, /* 16..19 */
        kTagAllocate, 8u, 8u, 4096u, 0u,          /* 20..24: alignment in, base and size out */
        kTagGetPitch, 4u, 4u, 0u,                 /* 25..28 */
        0u,
    };
    constexpr uint32_t n = sizeof(w) / sizeof(w[0]);
    w[0] = n * 4u;
    if (!mbox_call(w, n)) {
        klog("[MALUM-PI4-FB] the firmware didn't answer the framebuffer request\n");
        return false;
    }
    const uint32_t bus = w[23], bytes = w[24], pitch = w[28], aw = w[5], ah = w[6], depth = w[15];
    klog("[MALUM-PI4-FB] firmware framebuffer: bus 0x%08x, %u bytes, %ux%u, %u bpp, pitch %u, order %u\n", bus, bytes,
         aw, ah, depth, pitch, w[19]);
    if (bus == 0u || bytes == 0u || depth != 32u || pitch < aw * 4u || aw == 0u || ah == 0u) return false;
    out.pa = bus & 0x3FFFFFFFu;
    out.bytes = bytes;
    out.width = aw;
    out.height = ah;
    out.pitch = pitch;
    g_fb = out;
    return true;
}

const Framebuffer &framebuffer() noexcept {
    return g_fb;
}

} // namespace malum::pi4
