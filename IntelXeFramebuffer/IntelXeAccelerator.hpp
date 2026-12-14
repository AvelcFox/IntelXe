#pragma once

#include "IOGraphicsAccelerator2.hpp"
#include "IOAccel2Subclasses.hpp"
#include "IntelXeMemoryManager.hpp"
#include "IntelXePPGTT.hpp"

#include <IOKit/IORangeAllocator.h>

class IntelXeGpuTask : public IOAccelTask {
    OSDeclareDefaultStructors(IntelXeGpuTask)
};

class IntelXeSysMemory : public IOAccelSysMemory {
    OSDeclareDefaultStructors(IntelXeSysMemory)
};

class IntelXeResource : public IOAccelResource2 {
    OSDeclareDefaultStructors(IntelXeResource)

public:
    IOReturn rebuildPagingBuffer() override;
    IOReturn getLevelOffset(uint8_t face, uint8_t level, int *outOffset) override;
    IOReturn getBackingLevelOffset(uint8_t face, uint8_t level, int *outOffset) override;
    void calculateIOSurfaceDeviceCacheVRAMBytes(uint64_t *a, uint64_t *b) override;
    IOReturn addToAperture() override;
    void removeFromAperture() override;
    IOMemoryDescriptor *getApertureMemoryDescriptor(uint64_t *outOffset) override;
};

class IntelXeEventMachine : public IOAccelEventMachineFast2 {
    OSDeclareDefaultStructors(IntelXeEventMachine)

public:
    bool init(IOGraphicsAccelerator2 *accel, uint32_t a, int b) override;
    void writeStamp(int idx, vendevtCommandRec *rec, uint32_t val) override;
    void prepareBarrier(vendevtBarrierRec *rec) override;
    void completeBarrier(vendevtBarrierRec *rec) override;
    void writeBarrierElement(vendevtBarrierRec *rec, int idx, uint32_t val) override;

private:
    bool fEmInitialized = false;
};

class IntelXeMemoryMap : public IOAccelMemoryMap {
    OSDeclareDefaultStructors(IntelXeMemoryMap)

public:
    IOReturn commitIntoGPUPageTable() override;
    void releaseFromGPUPageTable() override;
    IOReturn updateGPUPageTable() override;
};

class IntelXeDisplayMachine : public IOAccelDisplayMachine {
    OSDeclareDefaultStructors(IntelXeDisplayMachine)

public:
    void displayModeWillChange() override;
    void displayModeDidChange() override;
};

class IntelXe2DContext : public IOAccel2DContext2 {
    OSDeclareDefaultStructors(IntelXe2DContext)

public:
    IOReturn blitCopy(IOAccelEvent *ev, IOAccelResource2 *dst, IOAccelResource2 *src,
                      IOAccel2DBlitRectStruc *rects, uint32_t count) override;
    IOReturn blitFill(IOAccelEvent *ev, uint32_t color, IOAccelResource2 *dst,
                      IOAccel2DBlitRectStruc *rects, uint32_t count) override;
};

class IntelXeAccelerator : public IOGraphicsAccelerator2 {
    OSDeclareDefaultStructors(IntelXeAccelerator)

public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           IOUserClient **handler) override;

    uint64_t tmpTotalVRAM() override;
    uint64_t totalTextureMemory() override;
    bool isIdle() override;
    IOReturn submitSwapCopy(IOAccelEvent *ev, IOAccelResource2 *dst, IOAccelResource2 *src) override;
    void systemWillSleep() override;
    void systemDidWake() override;

    // Required pure-virtual overrides from IOGraphicsAccelerator2
    IOMemoryDescriptor *getStampMemory(unsigned int *outOffset) override;
    IOAccelEventMachine2 *newEventMachine() override;
    IOAccelTask *createUserGPUTask() override;
    IOReturn populateAccelConfig(IOAccelConfig *config) override;
    bool configureDevice(IOPCIDevice *device) override;
    void teardownDevice(IOPCIDevice *device) override;
    IOAccelTask *createKernelGPUTask() override;
    IOAccelDisplayMachine *newDisplayMachine() override;
    IOAccelContext2 *newGLContext() override;
    IOAccelContext2 *newCLContext() override;
    IOAccelSurface *newSurface() override;
    IOAccelContext2 *new2DContext() override;
    IOAccelContext2 *newVideoContext() override;
    IOAccelSysMemory *newSysMemory() override;
    IOAccelVidMemory *newVidMemory() override;
    IOAccelResource2 *newResource() override;
    IOAccelMemoryMap *newMemoryMap() override;

    void *stampMemory() const { return fStampAddr; }
    uint32_t stampMemorySize() const { return fStampAddr ? 65536U : 0U; }
    IntelXe::IntelXePPGTT &kernelPpgtt() { return fKernelPpgtt; }
    static IntelXeAccelerator *sharedInstance();

private:
    IOPCIDevice                  *fPciDevice = nullptr;
    IOBufferMemoryDescriptor     *fStampDesc = nullptr;
    void                         *fStampAddr = nullptr;
    IORangeAllocator             *fGpuVaAllocator = nullptr;
    IntelXe::IntelXeMemoryManager fAccelMemMgr {};
    IntelXe::IntelXePPGTT         fKernelPpgtt {};
};
