#include "IntelXeMemoryManager.hpp"

#ifdef KERNEL
#include <IOKit/IOLib.h>
#define XE_MM_LOG(fmt, ...) IOLog("[IntelXeMM] " fmt "\n", ##__VA_ARGS__)
#else
#include <stdlib.h>
#endif

namespace IntelXe {

IntelXeMemoryManager::~IntelXeMemoryManager() {
    shutdown();
}

bool IntelXeMemoryManager::isPowerOfTwo(uint64_t val) {
    return val != 0 && (val & (val - 1ULL)) == 0;
}

bool IntelXeMemoryManager::alignUpPage(uint64_t sizeBytes, uint64_t &outAligned) {
    outAligned = 0;
    if (sizeBytes == 0) {
        return false;
    }
    const uint64_t mask = kGgttPageSize - 1ULL;
    if (sizeBytes > (UINT64_MAX - mask)) {
        return false;
    }
    outAligned = (sizeBytes + mask) & ~mask;
    return outAligned != 0;
}

bool IntelXeMemoryManager::initialize(uint64_t budgetBytes, IntelXeGGTT *ggtt) {
    shutdown();
    if (budgetBytes == 0 || budgetBytes > kDefaultGraphicsBudgetBytes * 4ULL) {
        return false;
    }
    fBudgetBytes  = budgetBytes;
    fGgtt         = ggtt;
    fInitialized  = true;
    return true;
}

void IntelXeMemoryManager::abandonAndPinAll() {
    // If PLANE_SURF_A may still reference one of these allocations, releasing its
    // IOBufferMemoryDescriptor could return live scanout pages to the VM allocator.
    // Drop our handles without complete()/release(): this intentionally leaks the
    // prepared descriptors so the physical pages remain pinned until reboot.
    for (size_t i = 0; i < kMaxMemoryObjects; ++i) {
#ifdef KERNEL
        fSlots[i].descriptor = nullptr;
#else
        fSlots[i].hostBacking = nullptr;
#endif
        fSlots[i].obj = {};
    }
    fGgtt = nullptr;
    fBudgetBytes = 0;
    fAllocatedBytes = 0;
    fActiveCount = 0;
    fNextId = 1;
    fInitialized = false;
    fSimulateAllocFailure = false;
}

void IntelXeMemoryManager::shutdown() {
    for (size_t i = 0; i < kMaxMemoryObjects; ++i) {
        if (fSlots[i].obj.allocated) {
            destroySlot(fSlots[i]);
        }
    }
    fGgtt                 = nullptr;
    fBudgetBytes          = 0;
    fAllocatedBytes       = 0;
    fActiveCount          = 0;
    fNextId               = 1;
    fInitialized          = false;
    fSimulateAllocFailure = false;
}

void IntelXeMemoryManager::destroySlot(Slot &slot) {
    bool backingMustStayPinned = false;
    if (slot.obj.ggttMapped) {
        if (!fGgtt || !fGgtt->isInitialized() ||
            !fGgtt->unmapAndFree(slot.obj.ggttAllocId)) {
            // The GPU may still have a live translation to this backing memory.
            // Do not return these pages to the VM allocator.
            backingMustStayPinned = true;
#ifdef KERNEL
            XE_MM_LOG("WARNING: GGTT cleanup failed for object %u; leaking its prepared descriptor to pin pages",
                      slot.obj.id);
#endif
        }
    }

#ifdef KERNEL
    if (slot.descriptor) {
        if (backingMustStayPinned) {
            // Intentionally drop the handle without complete()/release().
            slot.descriptor = nullptr;
        } else {
            slot.descriptor->complete();
            slot.descriptor->release();
            slot.descriptor = nullptr;
        }
    }
#else
    if (slot.hostBacking) {
        if (!backingMustStayPinned) {
            free(slot.hostBacking);
        }
        slot.hostBacking = nullptr;
    }
#endif

    if (fAllocatedBytes >= slot.obj.sizeBytes) {
        fAllocatedBytes -= slot.obj.sizeBytes;
    } else {
        fAllocatedBytes = 0;
    }
    if (fActiveCount > 0) {
        --fActiveCount;
    }
    slot.obj = {};
}

bool IntelXeMemoryManager::allocate(uint64_t sizeBytes, uint64_t alignBytes, MemoryUsage usage,
                                    uint32_t flags, uint32_t &outId) {
    outId = 0;
    if (!fInitialized || fActiveCount >= kMaxMemoryObjects) {
        return false;
    }
    if (fSimulateAllocFailure) {
        return false;
    }

    uint64_t alignedSize = 0;
    if (!alignUpPage(sizeBytes, alignedSize) || alignedSize > kMaxSingleAllocBytes) {
        return false;
    }

    const uint64_t effAlign = (alignBytes == 0) ? kGgttPageSize : alignBytes;
    if (effAlign < kGgttPageSize || !isPowerOfTwo(effAlign)) {
        return false;
    }

    // Budget check (overflow-safe)
    if (alignedSize > fBudgetBytes || fAllocatedBytes > (fBudgetBytes - alignedSize)) {
        return false;
    }

    size_t freeIdx = kMaxMemoryObjects;
    for (size_t i = 0; i < kMaxMemoryObjects; ++i) {
        if (!fSlots[i].obj.allocated) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx >= kMaxMemoryObjects) {
        return false;
    }

    uint64_t physAddr = 0;
    void    *virtAddr = nullptr;

#ifdef KERNEL
    IOOptionBits options = kIODirectionInOut | kIOMemoryPhysicallyContiguous;
    if (flags & MemFlags::CpuVisible) {
        options |= kIOMemoryKernelUserShared;
    }
    // Note: Do NOT OR kIOMapWriteCombineCache / kIOMapInhibitCache into IOBufferMemoryDescriptor
    // options (kIOMapWriteCombineCache == 0x400 collides with kIOMemoryMapperNone).
    // CPU writes to getBytesNoCopy() are flushed explicitly via flushCpuCache() before GPU scanout.

    IOBufferMemoryDescriptor *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        options,
        static_cast<mach_vm_size_t>(alignedSize),
        0);
    if (!desc && !(flags & MemFlags::Contiguous)) {
        // Scatter/gather backing is allowed only for objects whose consumers map
        // individual physical pages (for example, through PPGTT).
        desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            options & ~static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
            static_cast<mach_vm_size_t>(alignedSize),
            0);
    }
    if (!desc) {
        XE_MM_LOG("IOBufferMemoryDescriptor allocation failed (%llu bytes)",
                  static_cast<unsigned long long>(alignedSize));
        return false;
    }
    if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        desc->release();
        return false;
    }

    IOByteCount segLen = 0;
    const IOPhysicalAddress segPhys = desc->getPhysicalSegment(0, &segLen);
    const IOByteCount requiredSegmentLength =
        (flags & MemFlags::Contiguous) ? static_cast<IOByteCount>(alignedSize)
                                       : static_cast<IOByteCount>(kGgttPageSize);
    if (segPhys == 0 || segLen < requiredSegmentLength ||
        !IntelXeGGTT::isValidPhysAddr(static_cast<uint64_t>(segPhys))) {
        desc->complete();
        desc->release();
        return false;
    }
    physAddr = static_cast<uint64_t>(segPhys);
    if (flags & MemFlags::CpuVisible) {
        virtAddr = desc->getBytesNoCopy();
        if (virtAddr) {
            bzero(virtAddr, static_cast<size_t>(alignedSize));
        }
    }
    fSlots[freeIdx].descriptor = desc;
#else
    // Host-side deterministic physical backing simulation (aligned to effAlign)
    const uint64_t alignMask = effAlign - 1ULL;
    if (fSimPhysCursor > (kTglMaxPhysAddr - alignedSize - alignMask)) {
        return false;
    }
    physAddr = (fSimPhysCursor + alignMask) & ~alignMask;
    if (!IntelXeGGTT::isValidPhysAddr(physAddr)) {
        return false;
    }
    fSimPhysCursor = physAddr + alignedSize;
    if (flags & MemFlags::CpuVisible) {
        void *buf = calloc(1U, static_cast<size_t>(alignedSize));
        if (!buf) {
            return false;
        }
        fSlots[freeIdx].hostBacking = buf;
        virtAddr = buf;
    } else {
        fSlots[freeIdx].hostBacking = nullptr;
        virtAddr = nullptr;
    }
#endif

    GpuMemoryObject &obj = fSlots[freeIdx].obj;
    obj.id          = fNextId++;
    obj.sizeBytes   = alignedSize;
    obj.alignBytes  = effAlign;
    obj.cpuPhysAddr = physAddr;
    obj.cpuVirtAddr = virtAddr;
    obj.ggttOffset  = kInvalidGgttOffset;
    obj.ggttAllocId = 0;
    obj.refCount    = 1;
    obj.domain      = MemoryDomain::SystemMemory;
    obj.usage       = usage;
    obj.flags       = flags;
    obj.ggttMapped  = false;
    obj.allocated   = true;

    fAllocatedBytes += alignedSize;
    ++fActiveCount;
    outId = obj.id;
    return true;
}

bool IntelXeMemoryManager::retain(uint32_t id) {
    if (!fInitialized || id == 0) {
        return false;
    }
    Slot *slot = findSlot(id);
    if (!slot || slot->obj.refCount == UINT32_MAX) {
        return false;
    }
    ++slot->obj.refCount;
    return true;
}

bool IntelXeMemoryManager::release(uint32_t id) {
    if (!fInitialized || id == 0) {
        return false;
    }
    Slot *slot = findSlot(id);
    if (!slot || slot->obj.refCount == 0) {
        return false;
    }
    --slot->obj.refCount;
    if (slot->obj.refCount == 0) {
        destroySlot(*slot);
    }
    return true;
}

bool IntelXeMemoryManager::mapToGgtt(uint32_t id, GgttCachePolicy cache, uint64_t alignBytes) {
    if (!fInitialized || !fGgtt || !fGgtt->isInitialized()) {
        return false;
    }
    Slot *slot = findSlot(id);
    if (!slot) {
        return false;
    }
    if (slot->obj.ggttMapped) {
        return true;
    }

    GgttRange range {};
    if (!fGgtt->allocateRange(slot->obj.sizeBytes, alignBytes, range)) {
        return false;
    }

    // Publish ownership to the memory object before the first PTE write so a
    // failed/partial map can still be cleaned up by release()/shutdown().
    slot->obj.ggttOffset  = range.ggttOffset;
    slot->obj.ggttAllocId = range.allocId;
    slot->obj.ggttMapped  = true;

    bool mappedOk = false;
    if (slot->obj.flags & MemFlags::Contiguous) {
        mappedOk = fGgtt->mapContiguous(range.allocId, slot->obj.cpuPhysAddr, cache);
    } else {
        const uint32_t pageCount = range.pageCount;
#ifdef KERNEL
        const size_t bufBytes = static_cast<size_t>(pageCount) * sizeof(uint64_t);
        uint64_t *pages = static_cast<uint64_t *>(IOMalloc(bufBytes));
#else
        uint64_t *pages = static_cast<uint64_t *>(calloc(pageCount, sizeof(uint64_t)));
#endif
        if (pages) {
            bool physOk = true;
            for (uint32_t p = 0; p < pageCount; ++p) {
                pages[p] = getPagePhysAddr(id, p);
                if (pages[p] == 0ULL) {
                    physOk = false;
                    break;
                }
            }
            if (physOk) {
                mappedOk = fGgtt->mapPages(range.allocId, pages, pageCount, cache);
            }
#ifdef KERNEL
            IOFree(pages, bufBytes);
#else
            free(pages);
#endif
        }
    }

    if (!mappedOk) {
        if (fGgtt->unmapAndFree(range.allocId)) {
            slot->obj.ggttOffset  = kInvalidGgttOffset;
            slot->obj.ggttAllocId = 0;
            slot->obj.ggttMapped  = false;
        }
        return false;
    }
    return true;
}

bool IntelXeMemoryManager::unmapFromGgtt(uint32_t id) {
    if (!fInitialized || !fGgtt || !fGgtt->isInitialized()) {
        return false;
    }
    Slot *slot = findSlot(id);
    if (!slot || !slot->obj.ggttMapped) {
        return false;
    }

    if (!fGgtt->unmapAndFree(slot->obj.ggttAllocId)) {
        // Keep ownership metadata intact so release()/shutdown() can retry.
        return false;
    }
    slot->obj.ggttOffset  = kInvalidGgttOffset;
    slot->obj.ggttAllocId = 0;
    slot->obj.ggttMapped  = false;
    return true;
}

const GpuMemoryObject *IntelXeMemoryManager::getObject(uint32_t id) const {
    const Slot *slot = findSlotConst(id);
    return slot ? &slot->obj : nullptr;
}

IntelXeMemoryManager::Slot *IntelXeMemoryManager::findSlot(uint32_t id) {
    if (id == 0) {
        return nullptr;
    }
    for (size_t i = 0; i < kMaxMemoryObjects; ++i) {
        if (fSlots[i].obj.allocated && fSlots[i].obj.id == id) {
            return &fSlots[i];
        }
    }
    return nullptr;
}

const IntelXeMemoryManager::Slot *IntelXeMemoryManager::findSlotConst(uint32_t id) const {
    if (id == 0) {
        return nullptr;
    }
    for (size_t i = 0; i < kMaxMemoryObjects; ++i) {
        if (fSlots[i].obj.allocated && fSlots[i].obj.id == id) {
            return &fSlots[i];
        }
    }
    return nullptr;
}

uint64_t IntelXeMemoryManager::getPagePhysAddr(uint32_t id, uint32_t pageIndex) const {
    if (!fInitialized) {
        return 0;
    }
    const Slot *slot = findSlotConst(id);
    if (!slot || !slot->obj.allocated) {
        return 0;
    }
    const uint64_t byteOffset = static_cast<uint64_t>(pageIndex) << kGgttPageShift;
    if (byteOffset + kGgttPageSize > slot->obj.sizeBytes) {
        return 0;
    }
#ifdef KERNEL
    if (!slot->descriptor) {
        return 0;
    }
    IOByteCount segLen = 0;
    const IOPhysicalAddress segPhys =
        slot->descriptor->getPhysicalSegment(static_cast<IOByteCount>(byteOffset), &segLen);
    if (segPhys == 0 || segLen < kGgttPageSize ||
        !IntelXeGGTT::isValidPhysAddr(static_cast<uint64_t>(segPhys))) {
        return 0;
    }
    return static_cast<uint64_t>(segPhys);
#else
    return slot->obj.cpuPhysAddr + byteOffset;
#endif
}

bool IntelXeMemoryManager::flushCpuCache(uint32_t id) const {
    if (!fInitialized) {
        return false;
    }
    const Slot *slot = findSlotConst(id);
    if (!slot || !slot->obj.allocated) {
        return false;
    }
    return flushCpuCacheRange(id, 0ULL, slot->obj.sizeBytes);
}

bool IntelXeMemoryManager::flushCpuCacheRange(uint32_t id, uint64_t offset, uint64_t size) const {
    if (!fInitialized) {
        return false;
    }
    const Slot *slot = findSlotConst(id);
    if (!slot || !slot->obj.allocated) {
        return false;
    }
    if (offset > slot->obj.sizeBytes || size > (slot->obj.sizeBytes - offset)) {
        return false;
    }
    if (size == 0ULL) {
        return true;
    }
#if defined(KERNEL) && defined(__x86_64__)
    if (!slot->obj.cpuVirtAddr || slot->obj.sizeBytes == 0) {
        return false;
    }
    const uint64_t alignedOff = offset & ~63ULL;
    const uint64_t endOff     = offset + size;
    const uint8_t *base = static_cast<const uint8_t *>(slot->obj.cpuVirtAddr);
    __asm__ volatile("mfence" ::: "memory");
    for (uint64_t off = alignedOff; off < endOff; off += 64ULL) {
        __asm__ volatile("clflush (%0)" :: "r"(base + off) : "memory");
    }
    __asm__ volatile("mfence" ::: "memory");
#endif
    return true;
}

} // namespace IntelXe
