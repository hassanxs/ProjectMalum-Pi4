// SPDX-License-Identifier: MIT
/* Where Malum's drivers start on the Raspberry Pi 4 (BCM2711). So far: PCIe and the VL805 USB 3 controller
 * (pi4_pcie.cpp), brought up before the kernel looks for its root disk. build_malum_kext.py puts a call to the first
 * function in the place of bsd_init()'s call to IOFindBSDRoot(), and wants the other three names as well. As drivers/experimental/rk3588/rk3588_entry.cpp does. */

#include "pi4_pcie.hpp"
#include "trap_census.hpp"
#include "vma2_kpi.hpp"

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
    (void)malum::pi4::bring_up_usb3();
    return kpi_IOFindBSDRoot(name, name_size, device, flags);
}

/* kern.hv_vmm_present, which build_malum_kext.py sends here: what the kernel itself would have answered */
extern "C" int malum_hv_vmm_present_hook(void *oid, void *, int, void *request) {
    uint32_t set = 0u;
    (void)kpi_PE_get_default("vmm-present", &set, sizeof(set));
    int present = set != 0u;
    return kpi_sysctl_handle_int(oid, &present, 0, request);
}

extern "C" void malum_halt_hook(uint32_t) {}
