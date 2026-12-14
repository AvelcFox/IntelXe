#pragma once

#include <IOKit/IOUserClient.h>
#include <IOKit/IOMemoryDescriptor.h>

class IntelXePCI;

enum IntelXeUserClientSelector : uint32_t {
    kIntelXeSelectorSubmitBlitBatch           = 0,  // structIn: XeBlitRect[N] (render to current buffer)
    kIntelXeSelectorGetInfo                   = 1,  // scalarOut: [width, height, stride, ggttOffset, submits, rcsSubmits]
    kIntelXeSelectorSetDisplayMode            = 2,  // scalarIn[0]: 1 = IntelXe GPU surface, 0 = restore GOP desktop
    kIntelXeSelectorSubmitAndFlip             = 3,  // structIn: XeBlitRect[N] (render to Back Buffer + VSync Page Flip)
    kIntelXeSelectorSubmitRcsBatch            = 4,  // structIn: uint32_t[N] Gen12 RCS0 3D command batch
    kIntelXeSelectorUploadRcsState            = 5,  // scalarIn[0]: byteOffset, structIn: bytes (up to 4096 B) into 64KB PPGTT State Heap
    kIntelXeSelectorGetRcsHeapInfo            = 6,  // scalarOut: [stateHeapVa, stateHeapSize, frontFbVa, backFbVa, arenaBaseVa]
    kIntelXeSelectorMapUserSurface            = 7,  // scalarIn: [userVirtAddr, byteSize] -> scalarOut: [handle, gpuVa]
    kIntelXeSelectorUnmapUserSurface          = 8,  // scalarIn: [handle]
    kIntelXeSelectorSubmitRcsCommandTransaction = 9, // structIn: XeRcsTransactionWire -> structOut: XeTransactionResultWire
    kIntelXeSelectorSubmitBcsCommandBatch     = 10, // structIn: uint32_t[N] Gen12 BCS0 command batch
    kIntelXeSelectorMapUserSurfaceWithPolicy  = 11  // scalarIn: [userVirtAddr, byteSize, cachePolicy] -> scalarOut: [handle, gpuVa]
};

class IntelXeUserClient : public IOUserClient {
    OSDeclareDefaultStructors(IntelXeUserClient)

public:
    static constexpr uint32_t kMaxClientSurfaces = 512U;

    bool initWithTask(task_t owningTask, void *securityToken, UInt32 type,
                      OSDictionary *properties) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn clientClose(void) override;
    IOReturn externalMethod(uint32_t selector,
                            IOExternalMethodArguments *arguments,
                            IOExternalMethodDispatch *dispatch,
                            OSObject *target,
                            void *reference) override;

private:
    struct MappedClientSurface {
        uint32_t            kernelSlot = 0;
        IOMemoryDescriptor *desc       = nullptr;
    };

    void releaseAllMappedSurfaces();
    IOReturn mapUserSurfaceImpl(uint64_t userAddr, uint64_t byteSize,
                                uint64_t requestedPolicy,
                                uint64_t &outHandle, uint64_t &outGpuVa);

    IntelXePCI          *fProvider       = nullptr;
    task_t               fTask           = nullptr;
    MappedClientSurface *fMappedSurfaces = nullptr;
};
