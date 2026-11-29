#pragma once

#include "IOGraphicsAccelerator2.hpp"

class IntelXeAccelerator : public IOGraphicsAccelerator2 {
    OSDeclareDefaultStructors(IntelXeAccelerator)

public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    uint64_t tmpTotalVRAM() override;
    uint64_t totalTextureMemory() override;
    bool isIdle() override;

    // Required pure-virtual overrides from IOGraphicsAccelerator2
    void *getStampMemory(unsigned int *outSize) override;
    IOAccelEventMachine2 *newEventMachine() override;
    IOAccelTask *createUserGPUTask() override;
    IOReturn populateAccelConfig(IOAccelConfig *config) override;
    IOReturn configureDevice(IOPCIDevice *device) override;
    void teardownDevice(IOPCIDevice *device) override;
    IOAccelTask *createKernelGPUTask() override;
    IOAccelDisplayMachine2 *newDisplayMachine() override;
    IOAccelContext2 *newGLContext() override;
    IOAccelContext2 *newCLContext() override;
    IOAccelSurface *newSurface() override;
    IOAccelContext2 *new2DContext() override;
    IOAccelContext2 *newVideoContext() override;
    IOAccelSysMemory *newSysMemory() override;
    IOAccelVidMemory *newVidMemory() override;
    IOAccelResource2 *newResource() override;
    IOAccelMemoryMap *newMemoryMap() override;

private:
    IOPCIDevice *fPciDevice = nullptr;
};
