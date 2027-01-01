// SPDX-License-Identifier: MIT
/* A Metal device for WindowServer on the Raspberry Pi 4, which has no GPU driver. WindowServer aborts 30 s after it
 * starts without one. Metal finds devices by IOAccelerator services with a MetalPluginName; this one names Pumila's CPU
 * plug-in (MalumV3DMetal.bundle built with MALUM_CPU_ONLY, malum-metal/cpu/build_cpu_plugin.py), which draws
 * WindowServer's frames with the CPU and never uses the accelerator: every method of its user client answers
 * Unsupported. The same names as the Pi 5's V3D service (drivers/v3d71/malum_v3d_service.cpp), which Pumila publishes
 * this way when the GPU is offline (register_cpu_service). */

#include "pi4_accel.hpp"
#include "v3d_service_class.hpp"
#include "vma2_kpi.hpp"

namespace malum::pi4 {

namespace {

inline constexpr uint32_t kSvcInstanceSize = 0x400u;
inline constexpr uint32_t kUcInstanceSize = 0x200u;

v3d_svc::ServiceClass<kSvcInstanceSize> accelerator{};
v3d_svc::ServiceClass<kUcInstanceSize> clients{};
v3d_svc::Publication published{};
using DtorFn = void (*)(void *);
DtorFn g_uc_base_dtor = nullptr;

const OSMetaClass *svc_getMetaClass(const void *) noexcept {
    return accelerator.type.as_meta();
}
const OSMetaClass *uc_getMetaClass(const void *) noexcept {
    return clients.type.as_meta();
}
OSObject *alloc_none(const OSMetaClass *) noexcept {
    return nullptr;
}
void svc_dtor_noop(void *) noexcept {}

void uc_dtor_d1(void *self) noexcept {
    if (g_uc_base_dtor) g_uc_base_dtor(self);
}
void uc_dtor_d0(void *self) noexcept {
    uc_dtor_d1(self);
    kpi_IOFreeData(self, kUcInstanceSize);
}
bool uc_initWithTask4(void *self, task_t task, void *security, uint32_t type, OSDictionary *props) noexcept {
    return kpi_IOUserClient_initWithTask4(self, task, security, type, props);
}
IOReturn uc_clientClose(void *self) noexcept {
    kpi_IOService_terminate(static_cast<IOService *>(self), 0u);
    return kIOReturnSuccess;
}
uint32_t g_logged = 0; /* bring-up log: the first calls only */
IOReturn uc_clientMemoryForType(void *, uint32_t type, IOOptionBits *, IOMemoryDescriptor **) noexcept {
    if (g_logged < 16u && ++g_logged) klog("[MALUM-PI4-GPU] clientMemoryForType %u: refused\n", type);
    return kIOReturnBadArgument;
}
IOReturn uc_externalMethod(void *, uint32_t selector, IOExternalMethodArguments *, IOExternalMethodDispatch *,
                           OSObject *, void *) noexcept {
    if (g_logged < 16u && ++g_logged) klog("[MALUM-PI4-GPU] method %u: unsupported\n", selector);
    return kIOReturnUnsupported; /* no GPU: the CPU plug-in draws without it */
}

IOReturn svc_newUserClient5(void *self, task_t owning_task, void *security_id, uint32_t type,
                            OSDictionary *properties, IOUserClient **handler) noexcept {
    if (!owning_task || type != 0u) {
        klog("[MALUM-PI4-GPU] user client type %u refused\n", type);
        return kIOReturnBadArgument;
    }
    const IOReturn ret = clients.open(static_cast<IOService *>(self), handler, [&](IOService *client) {
        return uc_initWithTask4(client, owning_task, security_id, type, properties);
    });
    klog("[MALUM-PI4-GPU] user client for uid %u -> 0x%x\n", kpi_kauth_getuid(), ret);
    return ret;
}
IOReturn svc_newUserClient4(void *self, task_t owning_task, void *security_id, uint32_t type,
                            IOUserClient **handler) noexcept {
    return svc_newUserClient5(self, owning_task, security_id, type, nullptr, handler);
}

IOService *publish() noexcept {
    /* IOGPU when IOGPUFamily loads (it does on 26B131), else plain IOAccelerator: Metal matches either. */
    const OSMetaClass *base_meta = &kpi_gMetaClass_IOAccelerator;
    const uint64_t *base_table = kpi_vtable_IOAccelerator;
    uint32_t base_slots = kpi::kVtableSlotsIOAccelerator;
    auto construct = kpi_IOAccelerator_ctor;
    if (!kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily") &&
        *reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_IOGPU)) {
        base_meta = &kpi_gMetaClass_IOGPU;
        base_table = kpi_vtable_IOGPU;
        base_slots = kpi::kVtableSlotsIOGPU;
        construct = kpi_IOGPU_ctor;
    }
    void *mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool types = clients.type.init("IOAccelV3DUserClient", &kpi_gMetaClass_IOUserClient, kUcInstanceSize,
                                         alloc_none) &&
                       accelerator.type.init("MalumV3DAccelerator", base_meta, kSvcInstanceSize, alloc_none);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    if (!types) return nullptr;
    const bool tables =
        clients.prepare(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient,
                        [](uint64_t *m) {
                            g_uc_base_dtor = reinterpret_cast<DtorFn>(m[kpi::kSlotDtorD1]);
                            set_vslot(m, kpi::kSlotDtorD1, uc_dtor_d1);
                            set_vslot(m, kpi::kSlotDtorD0, uc_dtor_d0);
                            set_vslot(m, kpi::kSlotGetMetaClass, uc_getMetaClass);
                            set_vslot(m, kpi::kSlotUCInitWithTask4, uc_initWithTask4);
                            set_vslot(m, kpi::kSlotUCClientClose, uc_clientClose);
                            set_vslot(m, kpi::kSlotUCClientMemoryForType, uc_clientMemoryForType);
                            set_vslot(m, kpi::kSlotUCExternalMethod, uc_externalMethod);
                        }) &&
        accelerator.prepare(base_table, base_slots, [](uint64_t *m) {
            set_vslot(m, kpi::kSlotDtorD1, svc_dtor_noop);
            set_vslot(m, kpi::kSlotDtorD0, svc_dtor_noop);
            set_vslot(m, kpi::kSlotGetMetaClass, svc_getMetaClass);
            set_vslot(m, kpi::kSlotNewUserClient4, svc_newUserClient4);
            set_vslot(m, kpi::kSlotNewUserClient5, svc_newUserClient5);
        });
    if (!tables) return nullptr;
    auto *svc = accelerator.create(construct);
    auto *resources = kpi_IOService_getResourceService();
    if (!svc || !resources || !kpi_IOService_init(svc, nullptr)) return nullptr;
    kpi_IORegistryEntry_setName(svc, "MalumV3DAccelerator", nullptr);
    kpi_IORegistryEntry_setPropStr(svc, "IOClass", "MalumV3DAccelerator");
    kpi_IORegistryEntry_setPropStr(svc, "IOMatchCategory", "IOAccelerator");
    kpi_IORegistryEntry_setPropStr(svc, "IOUserClientClass", "IOAccelV3DUserClient");
    kpi_IORegistryEntry_setPropStr(svc, "MetalPluginName", "MalumV3DMetal");
    kpi_IORegistryEntry_setPropStr(svc, "MetalPluginClassName", "MalumV3DMTLDevice");
    kpi_IORegistryEntry_setPropStr(svc, "model", "Malum software renderer");
    kpi_IORegistryEntry_setPropU64(svc, "IOAccelRevision", 2ULL, 32u);
    kpi_IORegistryEntry_setPropU64(svc, "IOAcceleratorTypes", 1ULL, 32u);
    if (!kpi_IOService_attach(svc, resources)) return nullptr;
    if (!kpi_IOService_start(svc, resources)) {
        kpi_IOService_detach(svc, resources);
        return nullptr;
    }
    kpi_IOService_registerService(svc, 0);
    return svc;
}

} // namespace

bool register_cpu_accelerator() noexcept {
    const bool ok = published.install(publish);
    klog("[MALUM-PI4-GPU] %s\n", ok ? "CPU Metal device published (MalumV3DAccelerator, MalumV3DMetal plug-in)"
                                   : "no Metal device: WindowServer will not start");
    return ok;
}

} // namespace malum::pi4
