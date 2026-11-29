#pragma once

// Binary-compatible macOS 15 (IOAcceleratorFamily2 v485) headers for core child classes:
//   - IOAccelTask      (sizeof = 600 / 0x258, vtable slots 37..52)
//   - IOAccelSysMemory (sizeof = 408 / 0x198, vtable slots 37..67)
//   - IOAccelResource2 (sizeof = 384 / 0x180, vtable slots 37..80)
// Extracted directly from /System/Library/KernelCollections/SystemKernelExtensions.kc.

#include "IOGraphicsAccelerator2.hpp"
#include <IOKit/IORangeAllocator.h>

class IOAccelChannel2;
struct IOAccelNewResourceArgs;
struct IOAccelResourcePrivate;
struct IOAccelGetResourceInfoReturnData;

// ============================================================================
// IOAccelTask (inherits OSObject, sizeof = 600 / 0x258)
// ============================================================================
class IOAccelTask : public OSObject {
    OSDeclareDefaultStructors(IOAccelTask)

public:
    void release() const override;
    void free() override;

    /* 37 */ virtual bool init(IOGraphicsAccelerator2 *accel, uint32_t count, IORangeAllocator **allocators);
    /* 38 */ virtual IOReturn freeToAllocGPUAddress(IOAccelMemoryMap *map);
    /* 39 */ virtual void freeAllGPUMappings();
    /* 40 */ virtual void freeAllSysMemoryMappings();
    /* 41 */ virtual void freeAllVidMemoryMappings();
    /* 42 */ virtual uint64_t allocate(const IOAccelMemoryMap *map);
    /* 43 */ virtual void deallocate(const IOAccelMemoryMap *map, uint64_t addr);
    /* 44 */ virtual IOReturn reserve(uint32_t flags, uint64_t addr, uint64_t len);
    /* 45 */ virtual IOReturn describeDriverAllocations(IOAccelAllocationInfo *info);
    /* 46 */ virtual void _RESERVEDIOAccelTask0();
    /* 47 */ virtual void _RESERVEDIOAccelTask1();
    /* 48 */ virtual void _RESERVEDIOAccelTask2();
    /* 49 */ virtual void _RESERVEDIOAccelTask3();
    /* 50 */ virtual void _RESERVEDIOAccelTask4();
    /* 51 */ virtual void _RESERVEDIOAccelTask5();
    /* 52 */ virtual IOReturn freeWaitToAllocGPUAddress(IOAccelMemoryMap *map, bool wait);

private:
    uint8_t _ioAccelTaskReserved[600U - sizeof(OSObject)];
};

static_assert(sizeof(IOAccelTask) == 600U, "IOAccelTask size must match macOS 15 SystemKC (0x258)");

// ============================================================================
// IOAccelMemory & IOAccelSysMemory (inherits OSObject, sizeof = 408 / 0x198)
// ============================================================================
class IOAccelMemory : public OSObject {
    OSDeclareAbstractStructors(IOAccelMemory)

public:
    void release() const override;

    /* 37 */ virtual bool init(IOGraphicsAccelerator2 *accel);
    /* 38 */ virtual uint64_t getLength() const;
    /* 39 */ virtual uint64_t getDirtySize() const;
    /* 40 */ virtual uint64_t getResidentSize() const;
    /* 41 */ virtual IOAccelMemoryMap *createMappingInTask(IOAccelTask *task, uint32_t flags);
    /* 42 */ virtual IOAccelMemoryMap *createMappingInTaskAtAddressLength(IOAccelTask *task, uint32_t flags,
                                                                          uint64_t addr, uint64_t len);
    /* 43 */ virtual IOReturn prepare();
    /* 44 */ virtual void complete();
    /* 45 */ virtual IOPhysicalAddress getPhysicalSegment(uint64_t offset, uint64_t *length);
    /* 46 */ virtual IOReturn setPurgeable(uint32_t state, uint32_t *oldState);
    /* 47 */ virtual void setTag(uint32_t tag);
    /* 48 */ virtual uint32_t getTag();
    /* 49 */ virtual bool matchForReuse(void *args, uint64_t size);
    /* 50 */ virtual void _RESERVEDIOAccelMemory0();
    /* 51 */ virtual void _RESERVEDIOAccelMemory1();
    /* 52 */ virtual void _RESERVEDIOAccelMemory2();
    /* 53 */ virtual void _RESERVEDIOAccelMemory3();
    /* 54 */ virtual void _RESERVEDIOAccelMemory4();
    /* 55 */ virtual void _RESERVEDIOAccelMemory5();
};

class IOAccelSysMemory : public IOAccelMemory {
    OSDeclareDefaultStructors(IOAccelSysMemory)

public:
    void free() override;
    bool init(IOGraphicsAccelerator2 *accel) override;
    uint64_t getDirtySize() const override;
    uint64_t getResidentSize() const override;
    void complete() override;
    IOPhysicalAddress getPhysicalSegment(uint64_t offset, uint64_t *length) override;
    IOReturn setPurgeable(uint32_t state, uint32_t *oldState) override;
    void setTag(uint32_t tag) override;
    uint32_t getTag() override;
    bool matchForReuse(void *args, uint64_t size) override;

    /* 56 */ virtual IOReturn wire();
    /* 57 */ virtual void unwire();
    /* 58 */ virtual void orphanIt();
    /* 59 */ virtual void unorphanIt(IOAccelShared2 *shared);
    /* 60 */ virtual void increment_wire_count();
    /* 61 */ virtual void decrement_wire_count();
    /* 62 */ virtual void _RESERVEDIOAccelSysMemory0();
    /* 63 */ virtual void _RESERVEDIOAccelSysMemory1();
    /* 64 */ virtual void _RESERVEDIOAccelSysMemory2();
    /* 65 */ virtual void _RESERVEDIOAccelSysMemory3();
    /* 66 */ virtual void _RESERVEDIOAccelSysMemory4();
    /* 67 */ virtual void _RESERVEDIOAccelSysMemory5();

private:
    uint8_t _ioAccelSysMemoryReserved[408U - sizeof(IOAccelMemory)];
};

static_assert(sizeof(IOAccelSysMemory) == 408U, "IOAccelSysMemory size must match macOS 15 SystemKC (0x198)");

// ============================================================================
// IOAccelResource2 (inherits OSObject, sizeof = 384 / 0x180)
// ============================================================================
class IOAccelResource2 : public OSObject {
    OSDeclareAbstractStructors(IOAccelResource2)

public:
    int getRetainCount() const override;
    void retain() const override;
    void release() const override;
    void free() override;

    /* 37 */ virtual IOReturn initSurfaceBuffer(IOAccelSurface *surf, uint32_t a, uint32_t b,
                                                uint32_t c, uint32_t d, uint32_t e);
    /* 38 */ virtual IOReturn allocMemory(IOAccelShared2 *shared);
    /* 39 */ virtual IOReturn allocDataBufferMemory(IOAccelShared2 *shared, bool flag, uint32_t size);
    /* 40 */ virtual IOReturn allocFallbackMemory();
    /* 41 */ virtual bool init(IOGraphicsAccelerator2 *accel, IOAccelShared2 *shared, uint32_t type);
    /* 42 */ virtual IOReturn initialize(IOAccelNewResourceArgs *args, uint64_t argsSize);
    /* 43 */ virtual void initClientShared(IOAccelClientSharedRO *ro, IOAccelClientSharedRW *rw);
    /* 44 */ virtual void termClientShared(IOAccelClientSharedRO *ro, IOAccelClientSharedRW *rw);
    /* 45 */ virtual void copyResourcePrivate(IOAccelResourcePrivate *priv);
    /* 46 */ virtual void sharedRelease(IOAccelShared2 *shared);
    /* 47 */ virtual void dirtyLevel(uint32_t a, uint32_t b);
    /* 48 */ virtual IOReturn prepare();
    /* 49 */ virtual void complete();
    /* 50 */ virtual IOReturn load();
    /* 51 */ virtual void unload();
    /* 52 */ virtual IOReturn addToChannel(IOAccelChannel2 *chan, uint32_t flags);
    /* 53 */ virtual void removeFromChannel(IOAccelChannel2 *chan);
    /* 54 */ virtual void fallback();
    /* 55 */ virtual IOReturn getResourceInfo(IOAccelGetResourceInfoReturnData *outData, uint32_t *outSize);
    /* 56 */ virtual IOReturn pageon(IOAccelEvent *ev, bool flag);
    /* 57 */ virtual IOReturn pageon(IOAccelEvent *ev, bool flag, uint64_t offset);
    /* 58 */ virtual IOReturn pageoff(IOAccelEvent *ev, bool flag, bool *outPaged);
    /* 59 */ virtual IOReturn pageoff(IOAccelEvent *ev, bool flag, bool *outPaged, uint64_t offset);
    /* 60 */ virtual IOReturn rebuildPagingBuffer() = 0;
    /* 61 */ virtual uint32_t getMemoryAllocParameter();
    /* 62 */ virtual IOReturn getLevelOffset(uint8_t face, uint8_t level, int *outOffset) = 0;
    /* 63 */ virtual IOReturn getBackingLevelOffset(uint8_t face, uint8_t level, int *outOffset) = 0;
    /* 64 */ virtual void calculateIOSurfaceDeviceCacheVRAMBytes(uint64_t *a, uint64_t *b) = 0;
    /* 65 */ virtual IOReturn addToAperture() = 0;
    /* 66 */ virtual void removeFromAperture() = 0;
    /* 67 */ virtual IOMemoryDescriptor *getApertureMemoryDescriptor(uint64_t *outOffset) = 0;
    /* 68 */ virtual void dirtyFaceLevels(uint32_t a, uint32_t b);
    /* 69 */ virtual void dirtyBufferRange(uint32_t a, uint32_t b);
    /* 70 */ virtual IOReturn zeroVidMemory(IOAccelEvent *ev, uint64_t size);
    /* 71 */ virtual void scrubEvents();
    /* 72 */ virtual void dirtyBufferRange(uint64_t a, uint64_t b);
    /* 73 */ virtual void dirtyVendorCommand(uint32_t a, uint64_t b);
    /* 74 */ virtual void _RESERVEDIOAccelResource2();
    /* 75 */ virtual void _RESERVEDIOAccelResource3();
    /* 76 */ virtual void _RESERVEDIOAccelResource4();
    /* 77 */ virtual void _RESERVEDIOAccelResource5();
    /* 78 */ virtual IOReturn pageoffIfNeeded(uint32_t a, uint32_t b);
    /* 79 */ virtual IOReturn pageonIfNeeded();
    /* 80 */ virtual IOAccelEvent *gartEvent();

private:
    uint8_t _ioAccelResource2Reserved[384U - sizeof(OSObject)];
};

static_assert(sizeof(IOAccelResource2) == 384U, "IOAccelResource2 size must match macOS 15 SystemKC (0x180)");

// ============================================================================
// IOAccelEventMachine2 & IOAccelEventMachineFast2 (sizeof = 240 / 3376)
// ============================================================================
class IOAccelEventQueue;
struct vendevtCommandRec;
struct vendevtBarrierRec;

class IOAccelEventMachine2 : public OSObject {
    OSDeclareAbstractStructors(IOAccelEventMachine2)

public:
    void free() override;

    /* 37 */ virtual bool init(IOGraphicsAccelerator2 *accel, uint32_t a, int b);
    /* 38 */ virtual void *getClientTestEventFunc() = 0;
    /* 39 */ virtual uint32_t getNumStamps();
    /* 40 */ virtual void setStampBaseAddress(volatile uint32_t *base);
    /* 41 */ virtual uint32_t getStampOffset(int idx);
    /* 42 */ virtual void initEvent(IOAccelEvent *ev) = 0;
    /* 43 */ virtual void cleanEvent(IOAccelEvent *ev) = 0;
    /* 44 */ virtual void finishStamp(int idx) = 0;
    /* 45 */ virtual void finishAllStamps() = 0;
    /* 46 */ virtual bool testStamp(int idx) = 0;
    /* 47 */ virtual bool testAllStamps() = 0;
    /* 48 */ virtual bool testAllStampsUnlocked() = 0;
    /* 49 */ virtual void finishEventUnlocked(IOAccelEvent *ev) = 0;
    /* 50 */ virtual bool testEventUnlocked(IOAccelEvent *ev) = 0;
    /* 51 */ virtual void finishEvent(IOAccelEvent *ev) = 0;
    /* 52 */ virtual bool testEvent(IOAccelEvent *ev) = 0;
    /* 53 */ virtual void finishEventExcluding(IOAccelEvent *ev, int idx) = 0;
    /* 54 */ virtual bool testEventExcluding(IOAccelEvent *ev, int idx) = 0;
    /* 55 */ virtual void moveEvent(IOAccelEvent *dst, IOAccelEvent *src) = 0;
    /* 56 */ virtual void copyEvent(IOAccelEvent *dst, IOAccelEvent *src) = 0;
    /* 57 */ virtual void mergeEvent(IOAccelEvent *dst, IOAccelEvent *src) = 0;
    /* 58 */ virtual void copyEventExcluding(IOAccelEvent *dst, IOAccelEvent *src, int idx) = 0;
    /* 59 */ virtual void mergeEventExcluding(IOAccelEvent *dst, IOAccelEvent *src, int idx) = 0;
    /* 60 */ virtual void setEventStamp(int idx, IOAccelEvent *ev) = 0;
    /* 61 */ virtual uint32_t incrementStamp(int idx) = 0;
    /* 62 */ virtual void writeStampCommand(int idx, IOAccelEventQueue *q, vendevtCommandRec *rec) = 0;
    /* 63 */ virtual void writeEventStampCommand(int idx, IOAccelEventQueue *q, IOAccelEvent *ev, vendevtCommandRec *rec) = 0;
    /* 64 */ virtual void writeEventBarrierCommand(IOAccelEventQueue *q, IOAccelEvent *ev, vendevtBarrierRec *rec, int idx) = 0;
    /* 65 */ virtual void logCommandSubmission(int idx) = 0;
    /* 66 */ virtual bool stampIsIncremented() = 0;
    /* 67 */ virtual uint32_t getStamp(int idx) = 0;
    /* 68 */ virtual void checkGPUProgress() = 0;
    /* 69 */ virtual void checkChannelProgress(int idx) = 0;
    /* 70 */ virtual void eventTimeout(int idx) = 0;
    /* 71 */ virtual void signalStamp(int idx, uint32_t val);
    /* 72 */ virtual void collectAllLiveEventIfNeeded();
    /* 73 */ virtual IOReturn waitForStamp(int idx, uint32_t val, uint32_t *outVal);
    /* 74 */ virtual void enableStampInterrupt(int idx);
    /* 75 */ virtual void disableStampInterrupt(int idx);
    /* 76 */ virtual void deviceTerminatedUnlocked();
    /* 77 */ virtual void enableEventStampInterrupts(const IOAccelEvent *ev) = 0;
    /* 78 */ virtual void disableEventStampInterrupts(const IOAccelEvent *ev) = 0;
    /* 79 */ virtual void stop();
    /* 80 */ virtual void scrubEvent(IOAccelEvent *ev) = 0;
    /* 81 */ virtual IOReturn triage(char **outBuf, uint64_t *outLen) = 0;
    /* 82 */ virtual void _RESERVEDIOAccelEventMachine2();
    /* 83 */ virtual void _RESERVEDIOAccelEventMachine3();
    /* 84 */ virtual void _RESERVEDIOAccelEventMachine4();
    /* 85 */ virtual void _RESERVEDIOAccelEventMachine5();

private:
    uint8_t _ioAccelEventMachine2Reserved[240U - sizeof(OSObject)];
};

static_assert(sizeof(IOAccelEventMachine2) == 240U, "IOAccelEventMachine2 size must match macOS 15 (0xF0)");

class IOAccelEventMachineFast2 : public IOAccelEventMachine2 {
    OSDeclareAbstractStructors(IOAccelEventMachineFast2)

public:
    void free() override;
    bool init(IOGraphicsAccelerator2 *accel, uint32_t a, int b) override;
    void *getClientTestEventFunc() override;
    void initEvent(IOAccelEvent *ev) override;
    void cleanEvent(IOAccelEvent *ev) override;
    void finishStamp(int idx) override;
    void finishAllStamps() override;
    bool testStamp(int idx) override;
    bool testAllStamps() override;
    bool testAllStampsUnlocked() override;
    void finishEventUnlocked(IOAccelEvent *ev) override;
    bool testEventUnlocked(IOAccelEvent *ev) override;
    void finishEvent(IOAccelEvent *ev) override;
    bool testEvent(IOAccelEvent *ev) override;
    void finishEventExcluding(IOAccelEvent *ev, int idx) override;
    bool testEventExcluding(IOAccelEvent *ev, int idx) override;
    void moveEvent(IOAccelEvent *dst, IOAccelEvent *src) override;
    void copyEvent(IOAccelEvent *dst, IOAccelEvent *src) override;
    void mergeEvent(IOAccelEvent *dst, IOAccelEvent *src) override;
    void copyEventExcluding(IOAccelEvent *dst, IOAccelEvent *src, int idx) override;
    void mergeEventExcluding(IOAccelEvent *dst, IOAccelEvent *src, int idx) override;
    void setEventStamp(int idx, IOAccelEvent *ev) override;
    uint32_t incrementStamp(int idx) override;
    void writeStampCommand(int idx, IOAccelEventQueue *q, vendevtCommandRec *rec) override;
    void writeEventStampCommand(int idx, IOAccelEventQueue *q, IOAccelEvent *ev, vendevtCommandRec *rec) override;
    void writeEventBarrierCommand(IOAccelEventQueue *q, IOAccelEvent *ev, vendevtBarrierRec *rec, int idx) override;
    void logCommandSubmission(int idx) override;
    bool stampIsIncremented() override;
    uint32_t getStamp(int idx) override;
    void checkGPUProgress() override;
    void checkChannelProgress(int idx) override;
    void eventTimeout(int idx) override;
    void deviceTerminatedUnlocked() override;
    void enableEventStampInterrupts(const IOAccelEvent *ev) override;
    void disableEventStampInterrupts(const IOAccelEvent *ev) override;
    void scrubEvent(IOAccelEvent *ev) override;
    IOReturn triage(char **outBuf, uint64_t *outLen) override;

    /* 86 */ virtual void writeStamp(int idx, vendevtCommandRec *rec, uint32_t val) = 0;
    /* 87 */ virtual void prepareBarrier(vendevtBarrierRec *rec) = 0;
    /* 88 */ virtual void completeBarrier(vendevtBarrierRec *rec) = 0;
    /* 89 */ virtual void writeBarrierElement(vendevtBarrierRec *rec, int idx, uint32_t val) = 0;
    /* 90 */ virtual IOReturn waitForAnyStamp(IOAccelEvent *ev, int *outIdx);
    /* 91 */ virtual void _RESERVEDIOAccelEventMachineFast0();
    /* 92 */ virtual void _RESERVEDIOAccelEventMachineFast1();
    /* 93 */ virtual void _RESERVEDIOAccelEventMachineFast2();
    /* 94 */ virtual void _RESERVEDIOAccelEventMachineFast3();
    /* 95 */ virtual void _RESERVEDIOAccelEventMachineFast4();
    /* 96 */ virtual void _RESERVEDIOAccelEventMachineFast5();

private:
    uint8_t _ioAccelEventMachineFast2Reserved[3376U - sizeof(IOAccelEventMachine2)];
};

static_assert(sizeof(IOAccelEventMachineFast2) == 3376U, "IOAccelEventMachineFast2 size must match macOS 15 (0xD30)");

// ============================================================================
// IOAccelMemoryMap (inherits OSObject, sizeof = 280 / 0x118)
// ============================================================================
class IOAccelMemoryMap : public OSObject {
    OSDeclareAbstractStructors(IOAccelMemoryMap)

public:
    void release() const override;
    void free() override;

    /* 37 */ virtual bool init(IOGraphicsAccelerator2 *accel, IOAccelTask *task, IOAccelMemory *mem, uint32_t flags);
    /* 38 */ virtual bool matchOptionBits(uint32_t bits);
    /* 39 */ virtual uint64_t getGPUVirtualAddress();
    /* 40 */ virtual uint64_t getGPUVirtualAddressForUserProcess();
    /* 41 */ virtual IOReturn prepare();
    /* 42 */ virtual void complete();
    /* 43 */ virtual bool compatibleWith(IOAccelMemoryMap *other);
    /* 44 */ virtual IOReturn allocGPUVirtualAddress();
    /* 45 */ virtual IOReturn reserveGPUVirtualAddress(uint64_t addr, uint64_t len);
    /* 46 */ virtual void freeGPUVirtualAddress();
    /* 47 */ virtual uint64_t getLength() const;
    /* 48 */ virtual IOReturn commitIntoGPUPageTable() = 0;
    /* 49 */ virtual void releaseFromGPUPageTable() = 0;
    /* 50 */ virtual IOReturn updateGPUPageTable() = 0;
    /* 51 */ virtual uint64_t getGPUVirtualAddressLengthForUserProcess();
    /* 52 */ virtual uint64_t getAssignedGPUVirtualAddressLength() const;
    /* 53 */ virtual void _RESERVEDIOAccelMemoryMap1();
    /* 54 */ virtual void _RESERVEDIOAccelMemoryMap2();
    /* 55 */ virtual void _RESERVEDIOAccelMemoryMap3();
    /* 56 */ virtual void _RESERVEDIOAccelMemoryMap4();
    /* 57 */ virtual void _RESERVEDIOAccelMemoryMap5();
    /* 58 */ virtual IOReturn redirect(IOAccelMemory *mem);

private:
    uint8_t _ioAccelMemoryMapReserved[280U - sizeof(OSObject)];
};

static_assert(sizeof(IOAccelMemoryMap) == 280U, "IOAccelMemoryMap size must match macOS 15 (0x118)");

// ============================================================================
// IOAccelDisplayMachine (inherits IOService, sizeof = 376 / 0x178)
// ============================================================================
class IOAccelDisplayMachine : public IOService {
    OSDeclareAbstractStructors(IOAccelDisplayMachine)

public:
    void free() override;

    /* 268 */ virtual bool init(IOGraphicsAccelerator2 *accel);
    /* 269 */ virtual bool start(IOPCIDevice *pci);
    /* 270 */ virtual void stop();
    /* 271 */ virtual void displayModeWillChange() = 0;
    /* 272 */ virtual void displayModeDidChange() = 0;
    /* 273 */ virtual IOReturn initFramebufferResource(uint32_t a, uint32_t b, IOFramebuffer *fb, IOAccelResource2 *res);
    /* 274 */ virtual void destroyFramebufferResource(uint32_t a, uint32_t b, IOFramebuffer *fb, IOAccelResource2 *res);
    /* 275 */ virtual IOReturn triage(char **outBuf, uint64_t *outLen);
    /* 276 */ virtual void _RESERVEDIOAccelDisplayMachine1();
    /* 277 */ virtual void _RESERVEDIOAccelDisplayMachine2();
    /* 278 */ virtual void _RESERVEDIOAccelDisplayMachine3();
    /* 279 */ virtual void _RESERVEDIOAccelDisplayMachine4();
    /* 280 */ virtual void _RESERVEDIOAccelDisplayMachine5();
    /* 281 */ virtual void framebuffer_will_power_off(uint32_t idx);
    /* 282 */ virtual void framebuffer_did_power_on(uint32_t idx);
    /* 283 */ virtual void display_mode_will_change(uint32_t idx);
    /* 284 */ virtual void display_mode_did_change(uint32_t idx);
    /* 285 */ virtual void found_framebuffer(IOFramebuffer *fb);

private:
    uint8_t _ioAccelDisplayMachineReserved[376U - sizeof(IOService)];
};

static_assert(sizeof(IOAccelDisplayMachine) == 376U, "IOAccelDisplayMachine size must match macOS 15 (0x178)");
