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
