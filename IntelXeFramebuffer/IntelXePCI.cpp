#include "IntelXePCI.hpp"
#include "IntelXeDisplayDiagnostics.hpp"
#include "../Shared/IntelXeConstants.hpp"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <libkern/libkern.h>

#define XE_LOG(fmt, ...) IOLog("[IntelXe] " fmt "\n", ##__VA_ARGS__)

OSDefineMetaClassAndStructors(IntelXePCI, IOService)

bool IntelXePCI::init(OSDictionary *dictionary) {
    if (!IOService::init(dictionary)) {
        return false;
    }
    return true;
}

IOService *IntelXePCI::probe(IOService *provider, SInt32 *score) {
    char bootArgBuf[16] = {};
    if (PE_parse_boot_argn(IntelXe::kBootArgDisable, bootArgBuf, sizeof(bootArgBuf))) {
        XE_LOG("Disabled via boot-arg %s", IntelXe::kBootArgDisable);
        return nullptr;
    }

    auto *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) {
        return nullptr;
    }

    const uint16_t vendor = pci->configRead16(kIOPCIConfigVendorID);
    const uint16_t device = pci->configRead16(kIOPCIConfigDeviceID);
    if (vendor != IntelXe::kIntelVendorId || device != IntelXe::kTglLpGt2DeviceId) {
        XE_LOG("Skipping non-matching PCI device %04x:%04x", vendor, device);
        return nullptr;
    }

    if (score) {
        *score = 10000;
    }
    return this;
}

bool IntelXePCI::start(IOService *provider) {
    if (!IOService::start(provider)) {
        return false;
    }

    fPciDevice = OSDynamicCast(IOPCIDevice, provider);
    if (!fPciDevice) {
        XE_LOG("Provider is not an IOPCIDevice");
        return false;
    }

    if (!fPciDevice->open(this)) {
        XE_LOG("Failed to open IOPCIDevice");
        return false;
    }

    // Read-only identification & BAR inspection (no MMIO writes, no GPU reset)
    if (!readGpuIdentity()) {
        fPciDevice->close(this);
        return false;
    }

    if (!inspectPciBars()) {
        fPciDevice->close(this);
        return false;
    }

    logStolenMemoryConfig();

    // Ensure PCI memory decoding is enabled without altering bus-mastering or display state
    fPciDevice->setMemoryEnable(true);

    // Stage 2.3 / 2.4.1: Read-only BAR0 MMIO mapping and Display/Power Diagnostics
    IntelXe::DisplayEngineSnapshot snap {};
    if (fMmio.mapBar0(fPciDevice) && fMmio.captureDisplaySnapshot(snap)) {
        IntelXe::IntelXeMMIO::logDisplaySnapshot(snap);
        const auto hwSnap = IntelXe::IntelXeDisplayDiagnostics::capture(fMmio);
        IntelXe::IntelXeDisplayDiagnostics::logSnapshot(hwSnap);

        setProperty("IntelXe-Stage", "2.4.1-Power-AUX-Diagnostics");
        setProperty("IntelXe-SnapshotIntegrity", static_cast<uint32_t>(snap.integrity), 8);
        setProperty("IntelXe-HwDiagIntegrity", static_cast<uint32_t>(hwSnap.snapshotIntegrity), 8);
        setProperty("IntelXe-TRANS_CONF_A", snap.rawTransConfA, 32);
        setProperty("IntelXe-TRANS_DDI_FUNC_CTL_A", snap.rawTransDdiFuncCtlA, 32);
        setProperty("IntelXe-PLANE_CTL_A", snap.rawPlaneCtlA, 32);
        setProperty("IntelXe-PLANE_STRIDE_A", snap.rawPlaneStrideA, 32);
        setProperty("IntelXe-PLANE_SIZE_A", snap.rawPlaneSizeA, 32);
        setProperty("IntelXe-PLANE_SURF_A", snap.rawPlaneSurfA, 32);
        setProperty("IntelXe-DDI_BUF_CTL_A", snap.rawDdiBufCtlA, 32);
        if (snap.bytesPerRow.status == IntelXe::ParamStatus::Ok) {
            setProperty("IntelXe-BytesPerRow", snap.bytesPerRow.value, 32);
        }
    } else {
        XE_LOG("Stage 2.3 MMIO snapshot failed; continuing safely without MMIO access.");
        setProperty("IntelXe-Stage", "2.1-PCI-Discovery");
    }

    // Publish diagnostic properties to IORegistry
    setProperty("IntelXe-VendorID", fIdentity.vendorId, 16);
    setProperty("IntelXe-DeviceID", fIdentity.deviceId, 16);
    setProperty("IntelXe-RevisionID", fIdentity.revisionId, 8);
    setProperty("IntelXe-BAR0-Phys", fBar0.physAddr, 64);
    setProperty("IntelXe-BAR0-Size", fBar0.size, 64);
    setProperty("IntelXe-BAR2-Phys", fBar2.physAddr, 64);
    setProperty("IntelXe-BAR2-Size", fBar2.size, 64);

    registerService();
    XE_LOG("AUX transport: Disabled");
    XE_LOG("Diagnostics completed");
    return true;
}

void IntelXePCI::stop(IOService *provider) {
    fMmio.unmap();
    if (fPciDevice) {
        fPciDevice->close(this);
        fPciDevice = nullptr;
    }
    IOService::stop(provider);
}

void IntelXePCI::free() {
    IOService::free();
}

bool IntelXePCI::readGpuIdentity() {
    fIdentity.vendorId          = fPciDevice->configRead16(kIOPCIConfigVendorID);
    fIdentity.deviceId          = fPciDevice->configRead16(kIOPCIConfigDeviceID);
    fIdentity.revisionId        = fPciDevice->configRead8(kIOPCIConfigRevisionID);
    fIdentity.subsystemVendorId = fPciDevice->configRead16(kIOPCIConfigSubSystemVendorID);
    fIdentity.subsystemDeviceId = fPciDevice->configRead16(kIOPCIConfigSubSystemID);
    fIdentity.classCode         = fPciDevice->configRead32(kIOPCIConfigRevisionID) >> 8;

    XE_LOG("Detected GPU: %04x:%04x (rev %02x) Subsys %04x:%04x Class %06x",
           fIdentity.vendorId,
           fIdentity.deviceId,
           fIdentity.revisionId,
           fIdentity.subsystemVendorId,
           fIdentity.subsystemDeviceId,
           fIdentity.classCode);

    return (fIdentity.vendorId == IntelXe::kIntelVendorId &&
            fIdentity.deviceId == IntelXe::kTglLpGt2DeviceId);
}

bool IntelXePCI::inspectPciBars() {
    IODeviceMemory *bar0Mem = fPciDevice->getDeviceMemoryWithRegister(IntelXe::kPciBar0Offset);
    if (!bar0Mem) {
        XE_LOG("BAR0 (GTTMMADR, 0x10) not present!");
        return false;
    }
    fBar0.physAddr = bar0Mem->getPhysicalAddress();
    fBar0.size     = bar0Mem->getLength();
    fBar0.present  = true;

    IODeviceMemory *bar2Mem = fPciDevice->getDeviceMemoryWithRegister(IntelXe::kPciBar2Offset);
    if (!bar2Mem) {
        XE_LOG("BAR2 (GMADR, 0x18) not present!");
        return false;
    }
    fBar2.physAddr = bar2Mem->getPhysicalAddress();
    fBar2.size     = bar2Mem->getLength();
    fBar2.present  = true;

    XE_LOG("BAR0 (GTTMMADR): phys=0x%llx size=0x%llx (%llu MB)",
           static_cast<unsigned long long>(fBar0.physAddr),
           static_cast<unsigned long long>(fBar0.size),
           static_cast<unsigned long long>(fBar0.size >> 20));
    XE_LOG("BAR2 (GMADR):    phys=0x%llx size=0x%llx (%llu MB)",
           static_cast<unsigned long long>(fBar2.physAddr),
           static_cast<unsigned long long>(fBar2.size),
           static_cast<unsigned long long>(fBar2.size >> 20));

    if (fBar0.size != IntelXe::kExpectedGttmmadrSize) {
        XE_LOG("WARNING: Unexpected BAR0 size (expected %llu MB)",
               static_cast<unsigned long long>(IntelXe::kExpectedGttmmadrSize >> 20));
    }
    return true;
}

void IntelXePCI::logStolenMemoryConfig() {
    const uint16_t ggc  = fPciDevice->configRead16(IntelXe::kPciRegGgc);
    const uint32_t bdsm = fPciDevice->configRead32(IntelXe::kPciRegBdsm);
    const uint32_t bdsmBase = bdsm & 0xFFF00000U;
    XE_LOG("PCI GGC (0x50)=0x%04x, BDSM (0x5C)=0x%08x (Stolen Base=0x%08x)",
           ggc, bdsm, bdsmBase);
}
