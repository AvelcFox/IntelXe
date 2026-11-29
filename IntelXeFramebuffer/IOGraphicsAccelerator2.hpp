#pragma once

// Binary-compatible macOS 15 (Sequoia, IOAcceleratorFamily2 v485) header for IOGraphicsAccelerator2.
// Extracted directly from /System/Library/KernelCollections/SystemKernelExtensions.kc:
//   sizeof(IOGraphicsAccelerator2) = 3544 (0xDD8)
//   vtable slots 268..351 (84 virtual slots, including 17 pure-virtual slots)

#include <IOKit/graphics/IOAccelerator.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>

class IOAccelClientSharedRO;
class IOAccelClientSharedRW;
class IOAccelCommandDescriptor;
class IOAccelCommandQueue;
class IOAccelConfig;
class IOAccelContext2;
class IOAccelDevice2;
class IOAccelDisplayMachine2;
class IOAccelDisplayPipe2;
class IOAccelDrawable2;
class IOAccelEvent;
class IOAccelEventMachine2;
class IOAccelBlockFence;
class IOAccelContextEventFence;
class IOAccelMemory;
class IOAccelMemoryMap;
class IOAccelRemoteMemory;
class IOAccelResource2;
class IOAccelShared2;
class IOAccelSharedUserClient2;
class IOAccelStatistics2;
class IOAccelSurface;
class IOAccelSurfaceMTL;
class IOAccelSysMemory;
class IOAccelTask;
class IOAccelVidMemory;
class IOSurface;
struct IOAccelAllocationInfo;
class IOReportChannelList;

class IOGraphicsAccelerator2 : public IOAccelerator {
    OSDeclareAbstractStructors(IOGraphicsAccelerator2)

public:
    // --- Inherited IOService overrides implemented by IOGraphicsAccelerator2 ---
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    bool terminate(IOOptionBits options = 0) override;
    bool finalize(IOOptionBits options) override;
    IOWorkLoop *getWorkLoop() const override;
    IOReturn requestProbe(IOOptionBits options) override;
    IOReturn message(UInt32 type, IOService *provider, void *argument = nullptr) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           IOUserClient **handler) override;
    IOReturn configureReport(IOReportChannelList *channels, uint32_t action,
                             void *result, void *destination) override;
    IOReturn updateReport(IOReportChannelList *channels, uint32_t action,
                          void *result, void *destination) override;

    // --- Own virtual table slots 268..351 (exact binary order on macOS 15.x) ---
    /* 268 */ virtual void acceleratorDidLock(const char *file, int line);
    /* 269 */ virtual void acceleratorWillUnlock(const char *file, int line);
    /* 270 */ virtual uint64_t tmpTotalVRAM();
    /* 271 */ virtual uint64_t totalTextureMemory();
    /* 272 */ virtual bool isIdle();
    /* 273 */ virtual void *getStampMemory(unsigned int *outSize) = 0;
    /* 274 */ virtual IOAccelEventMachine2 *createEventMachine();
    /* 275 */ virtual IOAccelEventMachine2 *newEventMachine() = 0;
    /* 276 */ virtual IOAccelClientSharedRO *newClientSharedRO();
    /* 277 */ virtual IOAccelClientSharedRW *newClientSharedRW();
    /* 278 */ virtual void deleteClientSharedRO(IOAccelClientSharedRO *ro);
    /* 279 */ virtual void deleteClientSharedRW(IOAccelClientSharedRW *rw);
    /* 280 */ virtual IOAccelShared2 *createShared(task_t task);
    /* 281 */ virtual IOAccelSysMemory *createSysMemory();
    /* 282 */ virtual IOAccelVidMemory *createVidMemory(IOAccelShared2 *shared, IOAccelResource2 *res,
                                                        uint64_t size, void *args);
    /* 283 */ virtual IOAccelMemoryMap *createMemoryMap(IOAccelTask *task, IOAccelMemory *mem, uint32_t flags);
    /* 284 */ virtual IOAccelResource2 *createResource(IOAccelShared2 *shared, uint32_t type);
    /* 285 */ virtual IOAccelCommandDescriptor *createCommandDescriptor();
    /* 286 */ virtual void deleteCommandDescriptor(IOAccelCommandDescriptor *desc);
    /* 287 */ virtual IOAccelBlockFence *newBlockFence();
    /* 288 */ virtual void scrubEvents();
    /* 289 */ virtual IOAccelDrawable2 *createDrawable(IOAccelSurface *surf, IOAccelShared2 *shared, bool flag);
    /* 290 */ virtual uint32_t resourceTypeForIOSurface(IOSurface *surface);
    /* 291 */ virtual IOAccelDisplayPipe2 *createDisplayPipe(IOFramebuffer *fb, uint32_t index);
    /* 292 */ virtual IOMemoryDescriptor *createMemoryDescriptorWithAddressRange(uint64_t addr, uint64_t len,
                                                                                 uint32_t options, task_t task);
    /* 293 */ virtual IOMemoryDescriptor *createMemoryDescriptorWithPersistentMemoryDescriptor(IOMemoryDescriptor *md);
    /* 294 */ virtual IOBufferMemoryDescriptor *createBufferMemoryDescriptorWithOptions(uint32_t options,
                                                                                        vm_size_t capacity,
                                                                                        vm_offset_t alignment);
    /* 295 */ virtual IOBufferMemoryDescriptor *createBufferMemoryDescriptorInTaskWithOptions(task_t task,
                                                                                              uint32_t options,
                                                                                              vm_size_t capacity,
                                                                                              vm_offset_t alignment);
    /* 296 */ virtual void freeAllGPUMappings();
    /* 297 */ virtual void freeWaitToPrepareVidMemory(IOAccelVidMemory *mem, bool a, bool b);
    /* 298 */ virtual void freeWaitToPrepareVidMap(IOAccelMemoryMap *map, bool a, bool b);
    /* 299 */ virtual void unwireAllVidMemory();
    /* 300 */ virtual void freeAllVidMemoryMappings();
    /* 301 */ virtual bool pageoffSurfaceInLinear();
    /* 302 */ virtual void freeWaitToPrepareSysMemory(IOAccelSysMemory *mem, bool a);
    /* 303 */ virtual void freeWaitToPrepareSysMap(IOAccelMemoryMap *map, bool a);
    /* 304 */ virtual void collectGartWirings();
    /* 305 */ virtual void unwireAllSysMemory();
    /* 306 */ virtual void freeAllSysMemoryMappings();
    /* 307 */ virtual uint64_t getMaxSingleSysMemorySize();
    /* 308 */ virtual uint64_t getMaxWiredSysMemorySize();
    /* 309 */ virtual IOAccelTask *createUserGPUTask() = 0;
    /* 310 */ virtual void acceleratorFinalize();
    /* 311 */ virtual IOReturn submitSwapCopy(IOAccelEvent *ev, IOAccelResource2 *dst, IOAccelResource2 *src);
    /* 312 */ virtual IOReturn populateAccelConfig(IOAccelConfig *config) = 0;
    /* 313 */ virtual uint64_t calcMaxGPUPhysicalMemoryBytes(uint64_t totalRam);
    /* 314 */ virtual IOReturn configureDevice(IOPCIDevice *device) = 0;
    /* 315 */ virtual void teardownDevice(IOPCIDevice *device) = 0;
    /* 316 */ virtual IOAccelTask *createKernelGPUTask() = 0;
    /* 317 */ virtual void systemWillSleep();
    /* 318 */ virtual void systemDidWake();
    /* 319 */ virtual void systemWillChangeSpeed();
    /* 320 */ virtual void systemDidChangeSpeed();
    /* 321 */ virtual bool configIsHeadless();
    /* 322 */ virtual IOAccelDisplayMachine2 *newDisplayMachine() = 0;
    /* 323 */ virtual IOAccelShared2 *newShared();
    /* 324 */ virtual IOAccelSharedUserClient2 *newSharedUserClient();
    /* 325 */ virtual IOAccelDevice2 *newDevice();
    /* 326 */ virtual IOAccelContext2 *newGLContext() = 0;
    /* 327 */ virtual IOAccelContext2 *newCLContext() = 0;
    /* 328 */ virtual IOAccelSurface *newSurface() = 0;
    /* 329 */ virtual IOAccelContext2 *new2DContext() = 0;
    /* 330 */ virtual IOAccelContext2 *newVideoContext() = 0;
    /* 331 */ virtual IOAccelDisplayPipe2 *newDisplayPipe();
    /* 332 */ virtual IOAccelDrawable2 *newDrawable();
    /* 333 */ virtual IOAccelContext2 *newContext(uint32_t type);
    /* 334 */ virtual IOAccelSysMemory *newSysMemory() = 0;
    /* 335 */ virtual IOAccelVidMemory *newVidMemory() = 0;
    /* 336 */ virtual IOAccelResource2 *newResource() = 0;
    /* 337 */ virtual IOAccelCommandDescriptor *newCommandDescriptor();
    /* 338 */ virtual IOAccelStatistics2 *newStatistics();
    /* 339 */ virtual IOAccelMemoryMap *newMemoryMap() = 0;
    /* 340 */ virtual uint64_t getMaxResourceSize();
    /* 341 */ virtual IOAccelRemoteMemory *newRemoteMemory();
    /* 342 */ virtual IOAccelRemoteMemory *createRemoteMemory(IOAccelShared2 *shared, uint64_t a, uint32_t b, uint32_t c);
    /* 343 */ virtual IOAccelContextEventFence *newContextEventFence();
    /* 344 */ virtual IODMACommand *createIODMACommand();
    /* 345 */ virtual IOReturn triage(char **outBuf, uint64_t *outLen);
    /* 346 */ virtual void _RESERVEDIOGraphicsAccelerator3();
    /* 347 */ virtual void _RESERVEDIOGraphicsAccelerator4();
    /* 348 */ virtual void _RESERVEDIOGraphicsAccelerator5();
    /* 349 */ virtual IOReturn describeDriverAllocations(IOAccelAllocationInfo *info);
    /* 350 */ virtual IOAccelCommandQueue *newCommandQueue();
    /* 351 */ virtual void ktraceStateChanged();

private:
    // Pad object layout to exact macOS 15 sizeof(IOGraphicsAccelerator2) = 3544 (0xDD8)
    uint8_t _ioGraphicsAccel2Reserved[3544U - sizeof(IOAccelerator)];
};

static_assert(sizeof(IOGraphicsAccelerator2) == 3544U,
              "IOGraphicsAccelerator2 size must match macOS 15 SystemKC (0xDD8)");
