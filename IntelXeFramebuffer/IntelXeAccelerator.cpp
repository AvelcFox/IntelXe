#include "IntelXeAccelerator.hpp"
#include "IntelXePCI.hpp"
#include "IntelXeUserClient.hpp"
#include "../Shared/IntelXeConstants.hpp"

#include <IOKit/IOLib.h>
#include <libkern/libkern.h>

#define XE_ACCEL_LOG(fmt, ...) IOLog("[IntelXeAccel] " fmt "\n", ##__VA_ARGS__)

static IntelXeAccelerator *sSharedIntelXeAccel = nullptr;

IntelXeAccelerator *IntelXeAccelerator::sharedInstance() {
    return sSharedIntelXeAccel;
}

OSDefineMetaClassAndStructors(IntelXeGpuTask, IOAccelTask)
OSDefineMetaClassAndStructors(IntelXeSysMemory, IOAccelSysMemory)
OSDefineMetaClassAndStructors(IntelXeResource, IOAccelResource2)
OSDefineMetaClassAndStructors(IntelXeEventMachine, IOAccelEventMachineFast2)
OSDefineMetaClassAndStructors(IntelXeMemoryMap, IOAccelMemoryMap)
OSDefineMetaClassAndStructors(IntelXeDisplayMachine, IOAccelDisplayMachine)
OSDefineMetaClassAndStructors(IntelXe2DContext, IOAccel2DContext2)
OSDefineMetaClassAndStructors(IntelXeAccelerator, IOGraphicsAccelerator2)

bool IntelXeEventMachine::init(IOGraphicsAccelerator2 *accel, uint32_t a, int b) {
    if (fEmInitialized) {
        return true;
    }
    if (!IOAccelEventMachineFast2::init(accel, a, b)) {
        return false;
    }
    auto *xeAccel = OSDynamicCast(IntelXeAccelerator, accel);
    if (!xeAccel) {
        fEmInitialized = false;
        return false;
    }

    unsigned int stampOff = 0;
    (void)xeAccel->getStampMemory(&stampOff);
    void *stampBase = xeAccel->stampMemory();
    if (!stampBase || xeAccel->stampMemorySize() < (4U * sizeof(uint32_t))) {
        XE_ACCEL_LOG("IntelXeEventMachine::init() failed: usable stamp memory unavailable");
        fEmInitialized = false;
        return false;
    }

    setStampBaseAddress(reinterpret_cast<volatile uint32_t *>(stampBase));
    fEmInitialized = true;
    XE_ACCEL_LOG("IntelXeEventMachine::init(a=%u, b=%d) setStampBaseAddress(%p)",
                 a, b, stampBase);
    return true;
}

void IntelXeEventMachine::writeStamp(int idx, vendevtCommandRec *, uint32_t val) {
    auto *accel = IntelXeAccelerator::sharedInstance();
    if (!accel) {
        return;
    }
    auto *stamps = reinterpret_cast<volatile uint32_t *>(accel->stampMemory());
    const uint32_t maxSlots = accel->stampMemorySize() / sizeof(uint32_t);
    if (stamps && idx >= 0 && static_cast<uint32_t>(idx) < maxSlots) {
        __atomic_store_n(&stamps[idx], val, __ATOMIC_RELEASE);
    }
}
void IntelXeEventMachine::prepareBarrier(vendevtBarrierRec *) {}
void IntelXeEventMachine::completeBarrier(vendevtBarrierRec *) {}
void IntelXeEventMachine::writeBarrierElement(vendevtBarrierRec *, int idx, uint32_t val) {
    writeStamp(idx, nullptr, val);
}

IOReturn IntelXeMemoryMap::commitIntoGPUPageTable() {
    // Stage J bring-up: allow IOAccelResource2/shmem mapping creation for MTLIOAccelDevice.
    return kIOReturnSuccess;
}
void IntelXeMemoryMap::releaseFromGPUPageTable() {}
IOReturn IntelXeMemoryMap::updateGPUPageTable() {
    return kIOReturnSuccess;
}

void IntelXeDisplayMachine::displayModeWillChange() {
    XE_ACCEL_LOG("displayModeWillChange()");
}
void IntelXeDisplayMachine::displayModeDidChange() {
    XE_ACCEL_LOG("displayModeDidChange()");
}

IOReturn IntelXe2DContext::blitCopy(IOAccelEvent *, IOAccelResource2 *, IOAccelResource2 *,
                                    IOAccel2DBlitRectStruc *, uint32_t) {
    // No resource-to-resource copy path exists yet.
    return kIOReturnUnsupported;
}
IOReturn IntelXe2DContext::blitFill(IOAccelEvent *, uint32_t, IOAccelResource2 *,
                                    IOAccel2DBlitRectStruc *, uint32_t) {
    // The current BCS path only targets the diagnostic GOP surface; it does not
    // implement IOAccelResource2 fills or translate IOAccel blit rectangles.
    return kIOReturnUnsupported;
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
    char dummy[16] {};
    if (PE_parse_boot_argn(IntelXe::kBootArgDisable, dummy, sizeof(dummy)) ||
        PE_parse_boot_argn(IntelXe::kBootArgReadOnly, dummy, sizeof(dummy)) ||
        PE_parse_boot_argn(IntelXe::kBootArgNoAccel, dummy, sizeof(dummy))) {
        XE_ACCEL_LOG("probe() disabled by safety boot-arg");
        return nullptr;
    }
    int accelArg = 1;
    if (PE_parse_boot_argn("-intelxe_accel", &accelArg, sizeof(accelArg)) && accelArg == 0) {
        XE_ACCEL_LOG("probe() disabled by -intelxe_accel=0");
        return nullptr;
    }

    auto *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) {
        return nullptr;
    }
    const uint16_t vendor = pci->configRead16(kIOPCIConfigVendorID);
    const uint16_t device = pci->configRead16(kIOPCIConfigDeviceID);
    if (vendor != IntelXe::kIntelVendorId || !IntelXe::isSupportedTglDeviceId(device)) {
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
    sSharedIntelXeAccel = this;
    if (!IOGraphicsAccelerator2::start(provider)) {
        XE_ACCEL_LOG("IOGraphicsAccelerator2::start() returned false");
        if (sSharedIntelXeAccel == this) {
            sSharedIntelXeAccel = nullptr;
        }
        fPciDevice = nullptr;
        return false;
    }
    setProperty("IntelXeAccel-Stage", "FullDriver-Gen12");
    setProperty("MetalPluginName", "IntelXeMTLDriver");
    setProperty("MetalPluginClassName", "IntelXeMTLDevice");
    registerService();
    XE_ACCEL_LOG("start() succeeded and registerService() called (MetalPluginName=IntelXeMTLDriver)");
    return true;
}

void IntelXeAccelerator::stop(IOService *provider) {
    XE_ACCEL_LOG("stop() enter");
    IOGraphicsAccelerator2::stop(provider);
    if (sSharedIntelXeAccel == this) {
        sSharedIntelXeAccel = nullptr;
    }
    if (fStampDesc) {
        fStampDesc->complete();
        fStampDesc->release();
        fStampDesc = nullptr;
        fStampAddr = nullptr;
    }
    fPciDevice = nullptr;
}

IOReturn IntelXeAccelerator::newUserClient(task_t owningTask, void *securityID,
                                           UInt32 type, IOUserClient **handler) {
    if (type == IntelXe::kIntelXeAccelBridgeUserClientType) {
        if (!handler) {
            return kIOReturnBadArgument;
        }
        auto *uc = OSTypeAlloc(IntelXeUserClient);
        if (!uc) {
            return kIOReturnNoMemory;
        }
        if (!uc->initWithTask(owningTask, securityID, type, nullptr) || !uc->attach(this)) {
            uc->release();
            return kIOReturnError;
        }
        if (!uc->start(this)) {
            uc->detach(this);
            uc->release();
            return kIOReturnError;
        }
        *handler = uc;
        return kIOReturnSuccess;
    }
    return IOGraphicsAccelerator2::newUserClient(owningTask, securityID, type, handler);
}

uint64_t IntelXeAccelerator::tmpTotalVRAM() {
    return IntelXe::kDefaultGraphicsBudgetBytes;
}

uint64_t IntelXeAccelerator::totalTextureMemory() {
    return IntelXe::kDefaultGraphicsBudgetBytes;
}

bool IntelXeAccelerator::isIdle() {
    auto *pci = IntelXePCI::sharedInstance();
    if (!pci || !pci->commandSubmit().isInitialized()) {
        return true;
    }
    return !pci->commandSubmit().isGpuBusy();
}

IOReturn IntelXeAccelerator::submitSwapCopy(IOAccelEvent *, IOAccelResource2 *, IOAccelResource2 *) {
    // IOAccelResource2 private backing descriptor offsets are not exposed in the
    // extracted Sequoia headers; avoid guessing undocumented ABI fields.
    return kIOReturnUnsupported;
}

void IntelXeAccelerator::systemWillSleep() {
    XE_ACCEL_LOG("systemWillSleep()");
    IOGraphicsAccelerator2::systemWillSleep();
}

void IntelXeAccelerator::systemDidWake() {
    XE_ACCEL_LOG("systemDidWake()");
    IOGraphicsAccelerator2::systemDidWake();
    if (auto *pci = IntelXePCI::sharedInstance()) {
        (void)pci->wakeDisplayIfNeeded();
    }
}

IOMemoryDescriptor *IntelXeAccelerator::getStampMemory(unsigned int *outOffset) {
    constexpr uint32_t kStampMemBytes = 65536U; // 16 pages for up to 16 channels
    if (!fStampDesc) {
        fStampDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous, kStampMemBytes, 0);
        if (fStampDesc) {
            if (fStampDesc->prepare() == kIOReturnSuccess) {
                fStampAddr = fStampDesc->getBytesNoCopy();
                if (fStampAddr) {
                    bzero(fStampAddr, kStampMemBytes);
                } else {
                    // A prepared descriptor without a kernel VA cannot back the
                    // CPU-visible event stamps. Do not advertise it as usable.
                    fStampDesc->complete();
                    fStampDesc->release();
                    fStampDesc = nullptr;
                }
            } else {
                fStampDesc->release();
                fStampDesc = nullptr;
            }
        }
    }
    if (outOffset) {
        *outOffset = 0U;
    }
    XE_ACCEL_LOG("getStampMemory() -> desc=%p addr=%p offset=0 size=%u",
                 fStampDesc, fStampAddr, fStampDesc ? kStampMemBytes : 0U);
    return fStampDesc;
}

IOAccelEventMachine2 *IntelXeAccelerator::newEventMachine() {
    auto *em = OSTypeAlloc(IntelXeEventMachine);
    if (em) {
        if (!em->init(this, 1000U, 4)) {
            XE_ACCEL_LOG("newEventMachine() init failed");
            em->release();
            return nullptr;
        }
    }
    XE_ACCEL_LOG("newEventMachine() -> %p", em);
    return em;
}

IOAccelTask *IntelXeAccelerator::createUserGPUTask() {
    auto *t = OSTypeAlloc(IntelXeGpuTask);
    IORangeAllocator *allocs[1] = { fGpuVaAllocator };
    const bool ok = t && t->init(this, fGpuVaAllocator ? 1U : 0U, fGpuVaAllocator ? allocs : nullptr);
    XE_ACCEL_LOG("createUserGPUTask() t=%p init=%d alloc=%p", t, ok, fGpuVaAllocator);
    if (t && !ok) {
        t->release();
        return nullptr;
    }
    return t;
}

IOReturn IntelXeAccelerator::populateAccelConfig(IOAccelConfig *cfg) {
    if (cfg) {
        // Offset +0x00: const char *deviceName (used by IOGraphicsAccelerator2::start IOLogs)
        // Offset +0x0c: uint32_t accelCaps (published as "AccelCaps" property)
        auto *bytes = reinterpret_cast<uint8_t *>(cfg);
        static const char kAccelName[] = "IntelXe";
        const char *namePtr = kAccelName;
        memcpy(bytes + 0x00, &namePtr, sizeof(namePtr));
        const uint32_t caps = 0x00000007U;
        memcpy(bytes + 0x0c, &caps, sizeof(caps));
    }
    XE_ACCEL_LOG("populateAccelConfig(%p) name=IntelXe caps=0x7", cfg);
    return kIOReturnSuccess;
}

bool IntelXeAccelerator::configureDevice(IOPCIDevice *device) {
    XE_ACCEL_LOG("configureDevice(%p)", device);
    if (!fGpuVaAllocator) {
        fGpuVaAllocator = IORangeAllocator::withRange(
            0x10000000ULL, 0xE0000000ULL, 4096ULL, IORangeAllocator::kLocking);
        XE_ACCEL_LOG("GPU VA IORangeAllocator=%p [0x10000000..0xF0000000]", fGpuVaAllocator);
    }
    if (!fGpuVaAllocator) {
        XE_ACCEL_LOG("configureDevice() failed: GPU VA allocator allocation failed");
        return false;
    }

    if (!fAccelMemMgr.initialize(IntelXe::kDefaultGraphicsBudgetBytes, nullptr)) {
        XE_ACCEL_LOG("configureDevice() failed: GPU memory manager initialization failed");
        fGpuVaAllocator->release();
        fGpuVaAllocator = nullptr;
        return false;
    }

    if (!fKernelPpgtt.initialize(&fAccelMemMgr)) {
        XE_ACCEL_LOG("configureDevice() failed: kernel PPGTT initialization failed");
        fKernelPpgtt.shutdown();
        fAccelMemMgr.shutdown();
        fGpuVaAllocator->release();
        fGpuVaAllocator = nullptr;
        return false;
    }

    setProperty("IntelXeAccel-PpgttPml4", fKernelPpgtt.pml4PhysAddr(), 64);
    XE_ACCEL_LOG("Kernel 48-bit PPGTT initialized (PML4=0x%llx)",
                 static_cast<unsigned long long>(fKernelPpgtt.pml4PhysAddr()));
    return true;
}

void IntelXeAccelerator::teardownDevice(IOPCIDevice *device) {
    XE_ACCEL_LOG("teardownDevice(%p)", device);
    fKernelPpgtt.shutdown();
    fAccelMemMgr.shutdown();
    if (fGpuVaAllocator) {
        fGpuVaAllocator->release();
        fGpuVaAllocator = nullptr;
    }
}

IOAccelTask *IntelXeAccelerator::createKernelGPUTask() {
    auto *t = OSTypeAlloc(IntelXeGpuTask);
    IORangeAllocator *allocs[1] = { fGpuVaAllocator };
    const bool ok = t && t->init(this, fGpuVaAllocator ? 1U : 0U, fGpuVaAllocator ? allocs : nullptr);
    XE_ACCEL_LOG("createKernelGPUTask() t=%p init=%d alloc=%p", t, ok, fGpuVaAllocator);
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
