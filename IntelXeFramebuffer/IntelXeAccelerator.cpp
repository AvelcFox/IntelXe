#include "IntelXeAccelerator.hpp"
#include "../Shared/IntelXeConstants.hpp"

#include <IOKit/IOLib.h>
#include <libkern/libkern.h>

#define XE_ACCEL_LOG(fmt, ...) IOLog("[IntelXeAccel] " fmt "\n", ##__VA_ARGS__)

OSDefineMetaClassAndStructors(IntelXeAccelerator, IOGraphicsAccelerator2)

IOService *IntelXeAccelerator::probe(IOService *provider, SInt32 *score) {
    // Strictly opt-in via -intelxe_accel=1 until full IOAccelEventMachine2/DisplayMachine2 are implemented
    int accelOptIn = 0;
    if (!PE_parse_boot_argn("-intelxe_accel", &accelOptIn, sizeof(accelOptIn)) || accelOptIn != 1) {
        return nullptr;
    }

    auto *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) {
        return nullptr;
    }
    const uint16_t vendor = pci->configRead16(kIOPCIConfigVendorID);
    const uint16_t device = pci->configRead16(kIOPCIConfigDeviceID);
    if (vendor != IntelXe::kIntelVendorId || device != IntelXe::kTglLpGt2DeviceId) {
        return nullptr;
    }

    if (score) {
        *score = 1000;
    }
    XE_ACCEL_LOG("probe() matched Tiger Lake %04x:%04x", vendor, device);
    return this;
}

bool IntelXeAccelerator::start(IOService *provider) {
    XE_ACCEL_LOG("start() enter");
    fPciDevice = OSDynamicCast(IOPCIDevice, provider);
    if (!fPciDevice) {
        return false;
    }
    if (!IOGraphicsAccelerator2::start(provider)) {
        XE_ACCEL_LOG("IOGraphicsAccelerator2::start() returned false");
        fPciDevice = nullptr;
        return false;
    }
    setProperty("IntelXeAccel-Stage", "I.2-Skeleton");
    XE_ACCEL_LOG("start() succeeded");
    return true;
}

void IntelXeAccelerator::stop(IOService *provider) {
    XE_ACCEL_LOG("stop() enter");
    IOGraphicsAccelerator2::stop(provider);
    fPciDevice = nullptr;
}

uint64_t IntelXeAccelerator::tmpTotalVRAM() {
    return 256ULL * 1024ULL * 1024ULL;
}

uint64_t IntelXeAccelerator::totalTextureMemory() {
    return 512ULL * 1024ULL * 1024ULL;
}

bool IntelXeAccelerator::isIdle() {
    return true;
}

void *IntelXeAccelerator::getStampMemory(unsigned int *outSize) {
    if (outSize) {
        *outSize = 0;
    }
    return nullptr;
}

IOAccelEventMachine2 *IntelXeAccelerator::newEventMachine() { return nullptr; }
IOAccelTask *IntelXeAccelerator::createUserGPUTask() { return nullptr; }

IOReturn IntelXeAccelerator::populateAccelConfig(IOAccelConfig *) {
    XE_ACCEL_LOG("populateAccelConfig()");
    return kIOReturnSuccess;
}

IOReturn IntelXeAccelerator::configureDevice(IOPCIDevice *device) {
    XE_ACCEL_LOG("configureDevice(%p)", device);
    return kIOReturnSuccess;
}

void IntelXeAccelerator::teardownDevice(IOPCIDevice *device) {
    XE_ACCEL_LOG("teardownDevice(%p)", device);
}

IOAccelTask *IntelXeAccelerator::createKernelGPUTask() { return nullptr; }
IOAccelDisplayMachine2 *IntelXeAccelerator::newDisplayMachine() { return nullptr; }
IOAccelContext2 *IntelXeAccelerator::newGLContext() { return nullptr; }
IOAccelContext2 *IntelXeAccelerator::newCLContext() { return nullptr; }
IOAccelSurface *IntelXeAccelerator::newSurface() { return nullptr; }
IOAccelContext2 *IntelXeAccelerator::new2DContext() { return nullptr; }
IOAccelContext2 *IntelXeAccelerator::newVideoContext() { return nullptr; }
IOAccelSysMemory *IntelXeAccelerator::newSysMemory() { return nullptr; }
IOAccelVidMemory *IntelXeAccelerator::newVidMemory() { return nullptr; }
IOAccelResource2 *IntelXeAccelerator::newResource() { return nullptr; }
IOAccelMemoryMap *IntelXeAccelerator::newMemoryMap() { return nullptr; }
