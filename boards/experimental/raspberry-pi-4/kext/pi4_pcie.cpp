// SPDX-License-Identifier: MIT
/* BCM2711 PCIe root complex bring-up and the VL805 USB 3 controller, for the Raspberry Pi 4.
 *
 * The register offsets and values are those Linux (pcie-brcmstb.c, BCM2711 path) leaves in the root complex on this
 * board, read back from a running Raspberry Pi OS (docs/pi4: MISC_CTRL 0x88003480, RC_BAR2 0x4_0000_0011, MEM_WIN0
 * PCI 0xC0000000 at CPU 0x6_0000_0000 for 1 GiB, HARD_DEBUG 0x00200000). The sequence follows the Pi 5's
 * drivers/bcm2712/pcie_bcm2712.cpp; the BCM2711 has no RESCAL and no PHY setup over MDIO, and its bridge reset and
 * PERST# are bits 1 and 0 of RGR1_SW_INIT_1.
 *
 * The VL805 on a Pi 4 of revision 1.4 has no EEPROM of its own: after every PCIe reset the ARM asks the VideoCore to
 * load its firmware (mailbox tag 0x00030058, NOTIFY_XHCI_RESET, with the device's bus/device/function). */

#include "pi4_pcie.hpp"

namespace malum::pi4 {

namespace {

constexpr uint64_t kRcPa = 0xFD500000ULL;
constexpr uint32_t kRcBytes = 0x10000u;

constexpr uint32_t kCapRegs = 0x00acu;
constexpr uint32_t kVendorSpecificReg1 = 0x0188u;
constexpr uint32_t kPriv1IdVal3 = 0x043cu;
constexpr uint32_t kPriv1LinkCap = 0x04dcu;
constexpr uint32_t kMiscCtrl = 0x4008u;
constexpr uint32_t kMemWin0Lo = 0x400cu, kMemWin0Hi = 0x4010u;
constexpr uint32_t kRcBar1Lo = 0x402cu, kRcBar2Lo = 0x4034u, kRcBar2Hi = 0x4038u, kRcBar3Lo = 0x403cu;
constexpr uint32_t kPcieStatus = 0x4068u;
constexpr uint32_t kMemWin0BaseLimit = 0x4070u, kMemWin0BaseHi = 0x4080u, kMemWin0LimitHi = 0x4084u;
constexpr uint32_t kHardDebug = 0x4204u;
constexpr uint32_t kIntr2Clear = 0x4308u, kIntr2MaskSet = 0x4310u;
constexpr uint32_t kExtCfgData = 0x8000u, kExtCfgIndex = 0x9000u;
constexpr uint32_t kRgr1SwInit1 = 0x9210u;

constexpr uint32_t kInitBridge = 1u << 1, kInitPerst = 1u << 0;
constexpr uint32_t kStatusPhyLinkUp = 1u << 4, kStatusDlActive = 1u << 5, kStatusRcMode = 1u << 7;
constexpr uint32_t kHdSerdesIddq = 1u << 27, kHdL1ssEnable = 1u << 21;

constexpr uint32_t kVl805Id = 0x34831106u; /* device 0x3483, vendor VIA 0x1106 */
constexpr uint32_t kVl805Bdf = 1u << 20;   /* bus 1, device 0, function 0 */

/* VideoCore mailbox 0 (ARM reads) and 1 (ARM writes), bcm2711.dtsi mailbox@7e00b880. */
constexpr uint64_t kMboxPa = 0xFE00B880ULL;
constexpr uint32_t kMbox0Read = 0x00u, kMbox0Status = 0x18u, kMbox1Write = 0x20u, kMbox1Status = 0x38u;
constexpr uint32_t kMboxFull = 0x80000000u, kMboxEmpty = 0x40000000u;
constexpr uint32_t kMboxPropChannel = 8u;
/* One page the kernel doesn't use (below the packed image the firmware loads at 0x10000000, above the EL2 arena),
 * below 1 GiB so the VideoCore reaches it at 0xC0000000 + pa. */
constexpr uint64_t kMboxBufPa = 0x0C000000ULL;
constexpr uint32_t kVcBusAlias = 0xC0000000u;
constexpr uint32_t kTagNotifyXhciReset = 0x00030058u;

void rmw(MmioRegion &r, uint32_t off, uint32_t clear, uint32_t set) noexcept {
    r.wr32(off, (r.rd32(off) & ~clear) | set);
}

bool link_up(MmioRegion &rc) noexcept {
    const uint32_t st = rc.rd32(kPcieStatus);
    return (st & (kStatusPhyLinkUp | kStatusDlActive)) == (kStatusPhyLinkUp | kStatusDlActive);
}

uint32_t ep_rd32(MmioRegion &rc, uint32_t off) noexcept {
    rc.wr32(kExtCfgIndex, kVl805Bdf);
    (void)rc.rd32(kExtCfgIndex);
    return rc.rd32(kExtCfgData + (off & 0xffcu));
}

void ep_wr32(MmioRegion &rc, uint32_t off, uint32_t val) noexcept {
    rc.wr32(kExtCfgIndex, kVl805Bdf);
    (void)rc.rd32(kExtCfgIndex);
    rc.wr32(kExtCfgData + (off & 0xffcu), val);
}

/* One property-interface call with a single tag of one 32-bit value. Returns true when the firmware answered. */
bool mbox_tag_u32(uint32_t tag, uint32_t value, uint32_t &answer) noexcept {
    MmioRegion mbox{}, buf{};
    if (!mbox.map(kMboxPa, 0x40u) || !buf.map(kMboxBufPa, 0x1000u)) return false;
    const uint32_t words[] = {9u * 4u, 0u, tag, 4u, 0u, value, 0u, 0u, 0u};
    for (uint32_t i = 0; i < 9u; ++i) buf.wr32(i * 4u, words[i]);
    while (!(mbox.rd32(kMbox0Status) & kMboxEmpty)) (void)mbox.rd32(kMbox0Read);
    for (uint32_t us = 0; mbox.rd32(kMbox1Status) & kMboxFull; us += 10u) {
        if (us > 100000u) return false;
        udelay(10u);
    }
    const uint32_t msg = (kVcBusAlias | static_cast<uint32_t>(kMboxBufPa)) | kMboxPropChannel;
    mbox.wr32(kMbox1Write, msg);
    for (uint32_t us = 0; us <= 2000000u; us += 50u) {
        if (!(mbox.rd32(kMbox0Status) & kMboxEmpty) && mbox.rd32(kMbox0Read) == msg) {
            answer = buf.rd32(5u * 4u);
            return buf.rd32(4u) == 0x80000000u;
        }
        udelay(50u);
    }
    return false;
}

uint64_t g_xhci_base = 0u;

} // namespace

uint64_t bring_up_usb3() noexcept {
    MmioRegion rc{};
    if (!rc.map(kRcPa, kRcBytes)) {
        klog("[MALUM-PI4-PCIE] cannot map the root complex\n");
        return 0u;
    }
    /* While the firmware holds the bridge in reset (RGR1_SW_INIT_1 bit 1), reading any other register of the root
     * complex is an SError (seen on the 8 GB board): only this one is read before the bridge is out of reset. */
    const uint32_t sw_init = rc.rd32(kRgr1SwInit1);
    klog("[MALUM-PI4-PCIE] found RGR1_SW_INIT_1=0x%08x\n", sw_init);

    /* brcm_pcie_setup: bridge reset and PERST#, then the bridge out of reset, SerDes on. */
    rmw(rc, kRgr1SwInit1, 0u, kInitBridge | kInitPerst);
    udelay(200u);
    rmw(rc, kRgr1SwInit1, kInitBridge, 0u);
    udelay(200u);
    klog("[MALUM-PI4-PCIE] bridge out of reset: id=0x%08x status=0x%08x misc=0x%08x\n", rc.rd32(0x0u),
         rc.rd32(kPcieStatus), rc.rd32(kMiscCtrl));
    rmw(rc, kHardDebug, kHdSerdesIddq, 0u);
    udelay(200u);
    /* SCB0 4 GiB (0x11 << 27), SCB_ACCESS_EN, CFG_READ_UR_MODE, RCB_MPS_MODE, RCB_64B_MODE, burst 128 B. */
    rmw(rc, kMiscCtrl, (0x1fu << 27) | (3u << 20), (0x11u << 27) | (1u << 13) | (1u << 12) | (1u << 10) | (1u << 7));
    /* Inbound: PCI 0x4_0000_0000 -> CPU 0, 4 GiB. BAR1 and BAR3 off. */
    rc.wr32(kRcBar2Lo, 0x11u);
    rc.wr32(kRcBar2Hi, static_cast<uint32_t>(kPcieDmaOffset >> 32));
    rc.wr32(kRcBar1Lo, 0u);
    rc.wr32(kRcBar3Lo, 0u);
    if (!(rc.rd32(kPcieStatus) & kStatusRcMode)) {
        klog("[MALUM-PI4-PCIE] strapped as an endpoint, not a root complex\n");
        return 0u;
    }
    rc.wr32(kIntr2MaskSet, 0xffffffffu);
    rc.wr32(kIntr2Clear, 0xffffffffu);
    /* Outbound: CPU 0x6_0000_0000 .. +1 GiB -> PCI 0xC0000000. */
    rc.wr32(kMemWin0Lo, kPcieWinPci);
    rc.wr32(kMemWin0Hi, 0u);
    const uint32_t base_mb = static_cast<uint32_t>(kPcieWinCpu >> 20);
    const uint32_t limit_mb = static_cast<uint32_t>((kPcieWinCpu + 0x40000000ULL - 1u) >> 20);
    rmw(rc, kMemWin0BaseLimit, 0xfff0fff0u, ((base_mb & 0xfffu) << 4) | ((limit_mb & 0xfffu) << 20));
    rmw(rc, kMemWin0BaseHi, 0xffu, (base_mb >> 12) & 0xffu);
    rmw(rc, kMemWin0LimitHi, 0xffu, (limit_mb >> 12) & 0xffu);
    rmw(rc, kPriv1LinkCap, 0xc00u | 0xfu, 2u); /* no ASPM, Gen 2 */
    rc.wr16(kCapRegs + 0x30u, static_cast<uint16_t>((rc.rd16(kCapRegs + 0x30u) & ~0xfu) | 2u));
    rmw(rc, kPriv1IdVal3, 0xffffffu, 0x060400u); /* class: PCI-PCI bridge */
    rmw(rc, kVendorSpecificReg1, 0xcu, 0u);      /* little-endian */

    /* brcm_pcie_start_link: PERST# off, then up to 200 ms for the link. */
    rmw(rc, kRgr1SwInit1, kInitPerst, 0u);
    kpi_IOSleep(100u);
    uint32_t ms = 100u;
    while (ms < 300u && !link_up(rc)) {
        kpi_IOSleep(5u);
        ms += 5u;
    }
    if (!link_up(rc)) {
        klog("[MALUM-PI4-PCIE] link did not come up in %u ms (status=0x%08x)\n", ms, rc.rd32(kPcieStatus));
        return 0u;
    }
    rmw(rc, kHardDebug, 0u, kHdL1ssEnable);
    const uint16_t lnksta = rc.rd16(kCapRegs + 0x12u);
    klog("[MALUM-PI4-PCIE] link up after %u ms: Gen%u x%u\n", ms, lnksta & 0xfu, (lnksta >> 4) & 0x3fu);

    /* The bridge: bus 0 -> 1, memory window PCI 0xC0000000..0xC00FFFFF, no prefetchable or I/O window. */
    rc.wr32(0x18u, 0x00010100u);
    rc.wr32(0x20u, 0xc000c000u);
    rc.wr32(0x24u, 0x0000fff0u);
    rc.wr32(0x28u, 0u);
    rc.wr32(0x2cu, 0u);
    rc.wr32(0x1cu, 0x000000f0u);
    rmw(rc, 0x04u, 0u, 0x6u);

    const uint32_t id = ep_rd32(rc, 0x00u);
    const uint32_t cls = ep_rd32(rc, 0x08u);
    if (id != kVl805Id) {
        klog("[MALUM-PI4-PCIE] bus 1 device 0 is 0x%08x (class 0x%06x), not the VL805\n", id, cls >> 8);
        return 0u;
    }
    ep_wr32(rc, 0x04u, 0u);
    ep_wr32(rc, 0x10u, 0xffffffffu);
    const uint32_t bar_mask = ep_rd32(rc, 0x10u);
    ep_wr32(rc, 0x10u, kPcieWinPci);
    ep_wr32(rc, 0x14u, 0u);
    ep_wr32(rc, 0x04u, 0x0006u); /* memory space, bus master */
    klog("[MALUM-PI4-PCIE] VL805 (class 0x%06x rev %u) BAR0 mask 0x%08x -> 0x%08x at CPU 0x%llx\n", cls >> 8,
         cls & 0xffu, bar_mask, ep_rd32(rc, 0x10u), kPcieWinCpu);

    uint32_t answer = 0u;
    const bool fw = mbox_tag_u32(kTagNotifyXhciReset, kVl805Bdf, answer);
    klog("[MALUM-PI4-PCIE] VideoCore NOTIFY_XHCI_RESET: %s (0x%08x)\n", fw ? "done" : "no answer", answer);
    kpi_IOSleep(10u);

    MmioRegion x{};
    if (!x.map(kPcieWinCpu, 0x1000u)) {
        klog("[MALUM-PI4-PCIE] cannot map the xHCI\n");
        return 0u;
    }
    const uint32_t cap0 = x.rd32(0x00u), hcs1 = x.rd32(0x04u), hcc1 = x.rd32(0x10u);
    const uint32_t caplen = cap0 & 0xffu, ports = hcs1 >> 24;
    klog("[MALUM-PI4-PCIE] xHCI %x.%02x caplen %u slots %u ports %u HCCPARAMS1 0x%08x USBSTS 0x%08x\n", cap0 >> 24,
         (cap0 >> 16) & 0xffu, caplen, hcs1 & 0xffu, ports, hcc1, x.rd32(caplen + 0x04u));
    if (caplen == 0u || caplen > 0x80u || ports == 0u || ports > 16u) return 0u;
    for (uint32_t p = 0; p < ports; ++p) {
        const uint32_t sc = x.rd32(caplen + 0x400u + 0x10u * p);
        klog("[MALUM-PI4-PCIE] port %u PORTSC 0x%08x%s speed %u\n", p + 1u, sc, (sc & 1u) ? " connected" : "",
             (sc >> 10) & 0xfu);
    }
    g_xhci_base = kPcieWinCpu;
    return kPcieWinCpu;
}

} // namespace malum::pi4

extern "C" uint64_t malum_xhci_vl805_base() noexcept {
    return malum::pi4::g_xhci_base;
}
