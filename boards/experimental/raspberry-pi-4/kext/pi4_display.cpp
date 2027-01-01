// SPDX-License-Identifier: MIT
/* The Raspberry Pi 4's screen for macOS: drivers/experimental/rk3588/rk3588_hdmi_iomfb.cpp's IOMobileFramebuffer
 * service (it talks to WindowServer and doesn't touch RK3588 hardware), with this file in the place of
 * rk3588_display.cpp. WindowServer draws each frame with Pumila's CPU Metal plug-in; present() copies it into the
 * firmware's framebuffer (pi4_fb.cpp) and draws the pointer over it in software, since the firmware framebuffer has no
 * pointer plane. There is no GPU, so offer() declines every frame and the service always hands the CPU the desktop.
 * The firmware runs the HDMI output in 1080p60 (config/tryboot.txt), the service's fixed mode (rk3588_hdmi_mode.hpp). */

#include "pi4_display.hpp"
#include "pi4_fb.hpp"
#include "platform_helpers.hpp"
#include "../../../../drivers/experimental/rk3588/rk3588_iomfb.hpp"
#include "../../../../drivers/experimental/rk3588/rk3588_scanout.hpp"

namespace malum::rk3588_hdmi {

namespace {

constexpr uint32_t kMostPointer = 256; /* pointer pixels drawn per side at most */

IOLock *lock;
uint8_t *fb;            /* the firmware framebuffer, write-through */
uint32_t fb_pitch;      /* bytes per row */
uint32_t *shadow;       /* the desktop as last presented, without the pointer (cached) */
bool live, powered = true, copy_timed;
Layer pointer{};        /* the pointer as last drawn (its pixels only valid during present) */
Rect drawn{};           /* where it is on the screen, clipped; width 0: not drawn */
uint32_t *pointer_copy; /* its pixels, kMostPointer x kMostPointer */

uint8_t *half_byte; /* 16-bit float (0..1) -> 0..255, all 65536 values; anything else clamps, NaN is 0 */

void make_half_table() noexcept {
    for (uint32_t h = 0; h < 65536u; ++h) {
        uint32_t v;
        if (h & 0x8000u) v = 0;                                   /* negative */
        else if (h >= 0x7c01u) v = 0;                             /* NaN */
        else if (h >= 0x3c00u) v = 255;                           /* 1 and more */
        else {
            const uint32_t e = h >> 10, m = (h & 0x3ffu) | (e ? 0x400u : 0u);
            const uint32_t shift = 25u - (e ? e : 1u);            /* value = m / 2^shift */
            v = (m * 255u + (1u << (shift - 1u))) >> shift;
        }
        half_byte[h] = uint8_t(v);
    }
}

/* One row of RGhA (R, G, B, A as 16-bit floats) to opaque BGRA. */
void half_row(uint32_t *out, const uint64_t *in, uint32_t width) noexcept {
    uint64_t last = 0;
    uint32_t converted = 0xff000000u;
    for (uint32_t x = 0; x < width; ++x) {
        const uint64_t p = in[x];
        if (p != last) { /* neighbours are often equal */
            last = p;
            converted = 0xff000000u | uint32_t(half_byte[p & 0xffffu]) << 16 |
                        uint32_t(half_byte[(p >> 16) & 0xffffu]) << 8 | half_byte[(p >> 32) & 0xffffu];
        }
        out[x] = converted;
    }
}

/* Straight-alpha variant for the pointer: keeps alpha. */
uint32_t half_pixel(uint64_t p) noexcept {
    return uint32_t(half_byte[(p >> 48) & 0xffffu]) << 24 | uint32_t(half_byte[p & 0xffffu]) << 16 |
           uint32_t(half_byte[(p >> 16) & 0xffffu]) << 8 | half_byte[(p >> 32) & 0xffffu];
}

inline uint32_t *row(uint32_t y) noexcept {
    return reinterpret_cast<uint32_t *>(fb + uint64_t(y) * fb_pitch);
}

/* Puts the desktop back where the pointer was. */
void erase_pointer() noexcept {
    for (int32_t y = 0; y < drawn.height; ++y)
        mem_copy(row(drawn.y + y) + drawn.x, shadow + uint64_t(drawn.y + y) * kMode.width + drawn.x,
                 uint64_t(drawn.width) * 4);
    drawn = {};
}

/* Straight-alpha BGRA over the desktop, scaled from the layer's source to its target rectangle. */
void draw_pointer_at(const Layer &p) noexcept {
    if (!p.pixels || p.to.width <= 0 || p.to.height <= 0) return;
    const int32_t x0 = p.to.x < 0 ? 0 : p.to.x, y0 = p.to.y < 0 ? 0 : p.to.y;
    int32_t x1 = p.to.x + (p.to.width < int(kMostPointer) ? p.to.width : int(kMostPointer));
    int32_t y1 = p.to.y + (p.to.height < int(kMostPointer) ? p.to.height : int(kMostPointer));
    if (x1 > int(kMode.width)) x1 = kMode.width;
    if (y1 > int(kMode.height)) y1 = kMode.height;
    if (x0 >= x1 || y0 >= y1) return;
    for (int32_t y = y0; y < y1; ++y) {
        const uint32_t *under = shadow + uint64_t(y) * kMode.width;
        uint32_t *out = row(y);
        const int64_t v = p.from.y + int64_t(y - p.to.y) * p.from.height / p.to.height;
        for (int32_t x = x0; x < x1; ++x) {
            const int64_t u = p.from.x + int64_t(x - p.to.x) * p.from.width / p.to.width;
            const uint32_t s = p.pixels[v * p.stride + u], d = under[x], a = s >> 24;
            if (a == 0) {
                out[x] = d;
                continue;
            }
            const auto mix = [&](unsigned shift) {
                return ((((s >> shift) & 255) * a + ((d >> shift) & 255) * (255 - a) + 127) / 255) << shift;
            };
            out[x] = 0xff000000u | mix(16) | mix(8) | mix(0);
        }
    }
    drawn = {x0, y0, x1 - x0, y1 - y0};
}

/* A pointer layer's pixels only live during present(): keep a copy, to draw it again over a new desktop. */
void keep_pointer(const Layer &p) noexcept {
    pointer = p;
    if (!p.pixels || p.from.width <= 0 || p.from.height <= 0 || p.from.width > int(kMostPointer) ||
        p.from.height > int(kMostPointer)) {
        pointer.pixels = nullptr;
        return;
    }
    for (int32_t y = 0; y < p.from.height; ++y) {
        uint32_t *to = pointer_copy + uint64_t(y) * kMostPointer;
        if (p.half) {
            const auto *in = reinterpret_cast<const uint64_t *>(p.pixels + (uint64_t(p.from.y) + y) * p.stride) +
                             p.from.x;
            for (int32_t x = 0; x < p.from.width; ++x) to[x] = half_pixel(in[x]);
        } else {
            mem_copy(to, p.pixels + (uint64_t(p.from.y) + y) * p.stride + p.from.x, uint64_t(p.from.width) * 4);
        }
    }
    pointer.pixels = pointer_copy;
    pointer.half = false;
    pointer.stride = kMostPointer;
    pointer.from.x = pointer.from.y = 0;
}

void show_desktop() noexcept {
    for (uint32_t y = 0; y < kMode.height; ++y)
        mem_copy(row(y), shadow + uint64_t(y) * kMode.width, uint64_t(kMode.width) * 4);
    drawn = {};
}

} // namespace

IOReturn offer(uint32_t, uint64_t &, uint64_t &) noexcept {
    return kIOReturnUnsupported; /* no GPU: every frame is copied by the CPU in present() */
}

IOReturn present(const Frame &frame, uint64_t &ticks) noexcept {
    if (!live) return kIOReturnOffline;
    platform::ScopedIoLock guard(lock);
    const auto &main = frame.desktop;
    ticks = 0;
    if (main.updated) {
        const uint64_t start = copy_timed ? 0 : now_usec();
        if (!main.pixels) {
            for (uint32_t i = 0; i < kMode.width * kMode.height; ++i) shadow[i] = frame.background;
        } else {
            for (uint32_t y = 0; y < kMode.height; ++y) {
                if (main.half)
                    half_row(shadow + uint64_t(y) * kMode.width,
                             reinterpret_cast<const uint64_t *>(main.pixels + (uint64_t(main.from.y) + y) * main.stride) +
                                 main.from.x,
                             kMode.width);
                else
                    mem_copy(shadow + uint64_t(y) * kMode.width,
                             main.pixels + (uint64_t(main.from.y) + y) * main.stride + main.from.x,
                             uint64_t(kMode.width) * 4);
            }
        }
        if (powered) show_desktop();
        if (!copy_timed) {
            copy_timed = true;
            klog("[MALUM-PI4-DISPLAY] first desktop frame copied in %llu us (%s)\n", now_usec() - start,
                 main.half ? "RGhA converted" : "BGRA");
        }
    }
    if (frame.pointer.updated) keep_pointer(frame.pointer);
    if (powered && (main.updated || frame.pointer.updated)) {
        if (drawn.width) erase_pointer();
        draw_pointer_at(pointer);
    }
    if (main.updated) kpi_clock_get_uptime(&ticks);
    return kIOReturnSuccess;
}

void power_picture(bool on) noexcept {
    if (!live) return;
    platform::ScopedIoLock guard(lock);
    if (powered == on) return;
    powered = on;
    if (on) {
        show_desktop();
        draw_pointer_at(pointer);
    } else {
        for (uint32_t y = 0; y < kMode.height; ++y) mem_zero(row(y), uint64_t(kMode.width) * 4);
        drawn = {};
    }
}

} // namespace malum::rk3588_hdmi

namespace malum::pi4 {

bool start_display() noexcept {
    namespace hdmi = malum::rk3588_hdmi;
    const Framebuffer &f = framebuffer();
    if (!f.pa || f.width != hdmi::kMode.width || f.height != hdmi::kMode.height) {
        klog("[MALUM-PI4-DISPLAY] no %ux%u framebuffer; no screen\n", hdmi::kMode.width, hdmi::kMode.height);
        return false;
    }
    constexpr uint32_t kWriteThrough = 0xb; /* the VideoCore reads RAM and doesn't snoop the CPU's caches */
    const uint64_t base = f.pa & ~0xfffULL;
    auto *map = reinterpret_cast<uint8_t *>(
        kpi_io_map(base, (f.pa - base + f.bytes + 0xfffu) & ~0xfffULL, kWriteThrough, kVmProtReadWrite, 0));
    hdmi::shadow = static_cast<uint32_t *>(kpi_IOMallocData(hdmi::kFrameBytes));
    hdmi::pointer_copy = static_cast<uint32_t *>(kpi_IOMallocData(4 * hdmi::kMostPointer * hdmi::kMostPointer));
    hdmi::lock = kpi_IOLockAlloc();
    hdmi::half_byte = static_cast<uint8_t *>(kpi_IOMallocData(65536));
    if (hdmi::half_byte) hdmi::make_half_table();
    if (!map || !hdmi::shadow || !hdmi::pointer_copy || !hdmi::lock || !hdmi::half_byte ||
        !hdmi::init_notifications()) {
        klog("[MALUM-PI4-DISPLAY] out of memory or mappings\n");
        return false;
    }
    hdmi::fb = map + (f.pa - base);
    hdmi::fb_pitch = f.pitch;
    mem_zero(hdmi::shadow, hdmi::kFrameBytes);
    IORegistryEntry *entry = kpi_IOBSDRegistryEntryForDeviceTree(const_cast<char *>("/arm-io/disp0"));
    auto *nub = entry ? reinterpret_cast<IOService *>(const_cast<OSObject *>(
                            kpi_OSMetaClassBase_metaCast(reinterpret_cast<const OSObject *>(entry), "IOService")))
                      : nullptr;
    if (!nub) {
        klog("[MALUM-PI4-DISPLAY] no /arm-io/disp0 nub\n");
        return false;
    }
    hdmi::live = true;
    const bool ok = hdmi::register_iomfb(nub);
    klog("[MALUM-PI4-DISPLAY] %s: %ux%u at 0x%llx, pitch %u, memory attribute %x\n",
         ok ? "IOMobileFramebuffer registered" : "IOMobileFramebuffer not registered", f.width, f.height, f.pa,
         f.pitch, memory_attribute(hdmi::fb));
    return ok;
}

} // namespace malum::pi4
