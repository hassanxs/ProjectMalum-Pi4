// SPDX-License-Identifier: MIT
/* Where Malum's drivers start on the Raspberry Pi 4 (BCM2711). So far: PCIe and the VL805 USB 3 controller
 * (pi4_pcie.cpp), brought up before the kernel looks for its root disk. build_malum_kext.py puts a call to the first
 * function in the place of bsd_init()'s call to IOFindBSDRoot(), and wants the other three names as well. As drivers/experimental/rk3588/rk3588_entry.cpp does. */

#include "boot_device.hpp"
#include "nvram_controller.hpp"
#include "pi4_accel.hpp"
#include "eth_rp1_macb.hpp"
#include "../../../../drivers/experimental/rk3588/rtc_boot.hpp"
#include "pi4_display.hpp"
#include "pi4_fb.hpp"
#include "pi4_pcie.hpp"
#include "trap_census.hpp"
#include "usb_storage_rp1.hpp"
#include "vma2_kpi.hpp"
#include "xhci_rp1.hpp"

namespace {
constexpr uint64_t kGicdBase = 0xFF841000u;  // GIC-400 distributor, in the BCM2711's low-peripheral mode
constexpr uint64_t kGicdBytes = 0x1000u;
constexpr uint64_t kGicdIidr = 0x008u;
} // namespace

/* For the EL1 shim, which reads it from the first word of the kext's data: nothing switched on */
__attribute__((
    used, section(".data.malum_trap_abi"))) constinit malum::trap_census::Abi malum_trap_census_abi = [] {
    malum::trap_census::Abi abi{};
    abi.magic = malum::trap_census::kAbiMagic;
    return abi;
}();

extern "C" int malum_pi5_before_find_bsd_root(char *name, unsigned int name_size, uint32_t *device,
                                              uint32_t *flags) {
    const uintptr_t gicd = kpi_ml_io_map(kGicdBase, kGicdBytes);
    if (gicd == 0u) {
        kpi_IOLog("[MALUM-PI4] kext loaded; cannot map the GIC-400\n");
    } else if (*reinterpret_cast<const volatile uint32_t *>(gicd + kGicdIidr) == 0x0200143Bu) {
        kpi_IOLog("[MALUM-PI4] kext loaded; GIC-400 distributor answers (IIDR 0x0200143B)\n");
    } else {
        kpi_IOLog("[MALUM-PI4] kext loaded; the interrupt controller isn't the expected GIC-400\n");
    }
    /* As the Pi 5's entry: the startup partition from root=PARTUUID= first, then the disks' drivers. */
    malum::bootdev::init();
    /* macOS publishes IONVRAM only once a controller registers; mobileactivationd aborts on every launch without it
     * (docs/DAEMON-DIET.md). Variables persist in PI5NVRAM.BIN on the startup disk's BOOT partition, if it is there. */
    malum::nvram::register_controller();
    (void)malum::rtc::start_clock(); /* the time Pi OS passed on the kernel line (pi4_rtc.cpp) */
    if (malum::pi4::bring_up_usb3() != 0u) {
        const bool usb = malum::xhci::register_usb();
        kpi_IOLog(usb ? "[MALUM-PI4] USB 3 (VL805) driver started\n" : "[MALUM-PI4] USB 3 driver did not start\n");
    }
    /* The screen: the firmware's framebuffer, checked by writing a pattern and reading it back. */
    malum::pi4::Framebuffer fb{};
    if (malum::pi4::alloc_framebuffer(1920u, 1080u, fb)) {
        const uintptr_t va = kpi_ml_io_map(fb.pa & ~0xfffULL, (fb.bytes + 0xfffu) & ~0xfffu);
        if (va) {
            auto *px = reinterpret_cast<volatile uint32_t *>(va + (fb.pa & 0xfffu));
            for (uint32_t y = 0; y < fb.height; ++y)
                for (uint32_t x = 0; x < fb.width; ++x)
                    px[y * (fb.pitch / 4u) + x] = 0xff000000u | ((x * 255u / fb.width) << 16) | ((y * 255u / fb.height) << 8);
            malum::klog("[MALUM-PI4-FB] test pattern written; corner pixels read back 0x%08x 0x%08x\n", px[0],
                      px[(fb.height - 1u) * (fb.pitch / 4u) + fb.width - 1u]);
        }
        /* Before the display: WindowServer waits for TimeSync, which needs an Ethernet interface. */
        malum::eth::register_timesync_ethernet_stub();
        if (malum::pi4::start_display()) (void)malum::pi4::register_cpu_accelerator();
    }
    const int status = kpi_IOFindBSDRoot(name, name_size, device, flags);
    uint64_t root_id = 0u;
    if (name && name_size) {
        root_id = malum::bootdev::root_resolved(name);
        if (status == 0) malum::bootdev::publish_boot_uuid(root_id);
        if (status == 0) malum::nvram::root_device_resolved(name);
    }
    malum::bootdev::publish_other_disks(root_id, []() { malum::usb_stor::root_device_resolved(); });
    return status;
}

/* kern.hv_vmm_present, which build_malum_kext.py sends here: what the kernel itself would have answered */
extern "C" int malum_hv_vmm_present_hook(void *oid, void *, int, void *request) {
    uint32_t set = 0u;
    (void)kpi_PE_get_default("vmm-present", &set, sizeof(set));
    int present = set != 0u;
    return kpi_sysctl_handle_int(oid, &present, 0, request);
}

/* Halt and restart, with every file system unmounted: the NVRAM bank's last write. */
extern "C" void malum_halt_hook(uint32_t) {
    malum::nvram::quiesce();
}
