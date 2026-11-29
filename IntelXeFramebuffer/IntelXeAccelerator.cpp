#include "IntelXeAccelerator.hpp"
#include "../Shared/IntelXeConstants.hpp"

#include <IOKit/IOLib.h>
#include <libkern/libkern.h>

#define XE_ACCEL_LOG(fmt, ...) IOLog("[IntelXeAccel] " fmt "\n", ##__VA_ARGS__)

OSDefineMetaClassAndStructors(IntelXeGpuTask, IOAccelTask)
OSDefineMetaClassAndStructors(IntelXeSysMemory, IOAccelSysMemory)
OSDefineMetaClassAndStructors(IntelXeResource, IOAccelResource2)
OSDefineMetaClassAndStructors(IntelXeEventMachine, IOAccelEventMachineFast2)
OSDefineMetaClassAndStructors(IntelXeMemoryMap, IOAccelMemoryMap)
OSDefineMetaClassAndStructors(IntelXeDisplayMachine, IOAccelDisplayMachine)
OSDefineMetaClassAndStructors(IntelXe2DContext, IOAccel2DContext2)
OSDefineMetaClassAndStructors(IntelXeAccelerator, IOGraphicsAccelerator2)

void IntelXeEventMachine::writeStamp(int, vendevtCommandRec *, uint32_t) {}
void IntelXeEventMachine::prepareBarrier(vendevtBarrierRec *) {}
void IntelXeEventMachine::completeBarrier(vendevtBarrierRec *) {}
void IntelXeEventMachine::writeBarrierElement(vendevtBarrierRec *, int, uint32_t) {}

IOReturn IntelXeMemoryMap::commitIntoGPUPageTable() { return kIOReturnSuccess; }
void IntelXeMemoryMap::releaseFromGPUPageTable() {}
IOReturn IntelXeMemoryMap::updateGPUPageTable() { return kIOReturnSuccess; }

void IntelXeDisplayMachine::displayModeWillChange() {}
void IntelXeDisplayMachine::displayModeDidChange() {}

IOReturn IntelXe2DContext::blitCopy(IOAccelEvent *, IOAccelResource2 *, IOAccelResource2 *,
                                    IOAccel2DBlitRectStruc *, uint32_t) {
    return kIOReturnSuccess;
}
IOReturn IntelXe2DContext::blitFill(IOAccelEvent *, uint32_t, IOAccelResource2 *,
                                    IOAccel2DBlitRectStruc *, uint32_t) {
    return kIOReturnSuccess;
}

IOReturn IntelXeResource::rebuildPagingBuffer() { return kIOReturnSuccess; }
IOReturn IntelXeResource::getLevelOffset(uint8_t, uint8_t, int *outOffset) {
    if (outOffset) { *outOffset = 0; }
    return kIOReturnSuccess;
}
IOReturn IntelXeResource::getBackingLevelOffset(uint8_t, uint8_t, int *outOffset) {
    if (outOffset) { *outOffset = 0; }
    return kIOReturnSuccess;
}
void IntelXeResource::calculateIOSurfaceDeviceCacheVRAMBytes(uint64_t *a, uint64_t *b) {
    if (a) { *a = 0; }
    if (b) { *b = 0; }
}
IOReturn IntelXeResource::addToAperture() { return kIOReturnSuccess; }
void IntelXeResource::removeFromAperture() {}
IOMemoryDescriptor *IntelXeResource::getApertureMemoryDescriptor(uint64_t *outOffset) {
    if (outOffset) { *outOffset = 0; }
    return nullptr;
}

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
    if (fStampDesc) {
        fStampDesc->complete();
        fStampDesc->release();
        fStampDesc = nullptr;
        fStampAddr = nullptr;
    }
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
    if (!fStampDesc) {
        fStampDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous, 4096U, 0);
        if (fStampDesc && fStampDesc->prepare() == kIOReturnSuccess) {
            fStampAddr = fStampDesc->getBytesNoCopy();
            if (fStampAddr) {
                bzero(fStampAddr, 4096U);
            }
        } else if (fStampDesc) {
            fStampDesc->release();
            fStampDesc = nullptr;
        }
    }
    if (outSize) {
        *outSize = fStampAddr ? 4096U : 0U;
    }
    XE_ACCEL_LOG("getStampMemory() -> %p size=%u", fStampAddr, outSize ? *outSize : 0U);
    return fStampAddr;
}

IOAccelEventMachine2 *IntelXeAccelerator::newEventMachine() {
    auto *em = OSTypeAlloc(IntelXeEventMachine);
    XE_ACCEL_LOG("newEventMachine() -> %p", em);
    return em;
}

IOAccelTask *IntelXeAccelerator::createUserGPUTask() {
    auto *t = OSTypeAlloc(IntelXeGpuTask);
    const bool ok = t && t->init(this, 0, nullptr);
    XE_ACCEL_LOG("createUserGPUTask() t=%p init=%d", t, ok);
    if (t && !ok) {
        t->release();
        return nullptr;
    }
    return t;
}

IOReturn IntelXeAccelerator::populateAccelConfig(IOAccelConfig *cfg) {
    XE_ACCEL_LOG("populateAccelConfig(%p)", cfg);
    return kIOReturnSuccess;
}

bool IntelXeAccelerator::configureDevice(IOPCIDevice *device) {
    XE_ACCEL_LOG("configureDevice(%p)", device);
    if (fAccelMemMgr.initialize(IntelXe::kDefaultGraphicsBudgetBytes, nullptr)) {
        if (fKernelPpgtt.initialize(&fAccelMemMgr)) {
            setProperty("IntelXeAccel-PpgttPml4", fKernelPpgtt.pml4PhysAddr(), 64);
            XE_ACCEL_LOG("Kernel 48-bit PPGTT initialized (PML4=0x%llx)",
                         static_cast<unsigned long long>(fKernelPpgtt.pml4PhysAddr()));
        }
    }
    return true;
}

void IntelXeAccelerator::teardownDevice(IOPCIDevice *device) {
    XE_ACCEL_LOG("teardownDevice(%p)", device);
    fKernelPpgtt.shutdown();
    fAccelMemMgr.shutdown();
}

IOAccelTask *IntelXeAccelerator::createKernelGPUTask() {
    auto *t = OSTypeAlloc(IntelXeGpuTask);
    const bool ok = t && t->init(this, 0, nullptr);
    XE_ACCEL_LOG("createKernelGPUTask() t=%p init=%d", t, ok);
    if (t && !ok) {
        t->release();
        return nullptr;
    }
    return t;
}

IOAccelDisplayMachine *IntelXeAccelerator::newDisplayMachine() {
    auto *dm = OSTypeAlloc(IntelXeDisplayMachine);
    XE_ACCEL_LOG("newDisplayMachine() -> %p", dm);
    return dm;
}
IOAccelContext2 *IntelXeAccelerator::newGLContext() { return nullptr; }
IOAccelContext2 *IntelXeAccelerator::newCLContext() { return nullptr; }
IOAccelSurface *IntelXeAccelerator::newSurface() { return nullptr; }
IOAccelContext2 *IntelXeAccelerator::new2DContext() {
    return OSTypeAlloc(IntelXe2DContext);
}
IOAccelContext2 *IntelXeAccelerator::newVideoContext() { return nullptr; }
IOAccelSysMemory *IntelXeAccelerator::newSysMemory() { return OSTypeAlloc(IntelXeSysMemory); }
IOAccelVidMemory *IntelXeAccelerator::newVidMemory() { return nullptr; }
IOAccelResource2 *IntelXeAccelerator::newResource() { return OSTypeAlloc(IntelXeResource); }
IOAccelMemoryMap *IntelXeAccelerator::newMemoryMap() { return OSTypeAlloc(IntelXeMemoryMap); }
