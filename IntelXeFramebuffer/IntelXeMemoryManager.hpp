#pragma once

#include <stdint.h>
#include <stddef.h>
#include "IntelXeGGTT.hpp"

#ifdef KERNEL
#include <IOKit/IOBufferMemoryDescriptor.h>
#endif

namespace IntelXe {

constexpr size_t   kMaxMemoryObjects           = 1024;
constexpr uint64_t kDefaultGraphicsBudgetBytes = 1024ULL * 1024ULL * 1024ULL; // 1 GB budget on 8 GB host
constexpr uint64_t kMaxSingleAllocBytes        = 256ULL * 1024ULL * 1024ULL; // 256 MB per-object cap

enum class MemoryDomain : uint8_t {
    SystemMemory = 0, // Unified system RAM (Tiger Lake UMA)
    StolenMemory      // Reserved firmware/GOP stolen memory (read-only metadata)
};

enum class MemoryUsage : uint8_t {
    Framebuffer = 0,
    Surface,
    CommandBuffer,
    Scratch
};

namespace MemFlags {
constexpr uint32_t None            = 0;
constexpr uint32_t CpuVisible      = (1U << 0);
constexpr uint32_t GpuVisible      = (1U << 1);
constexpr uint32_t Contiguous      = (1U << 2);
constexpr uint32_t WriteCombine    = (1U << 3);
constexpr uint32_t Uncached        = (1U << 4);
constexpr uint32_t ScanoutEligible = (1U << 5);
} // namespace MemFlags

struct GpuMemoryObject {
    uint32_t     id          = 0;
    uint64_t     sizeBytes   = 0;
    uint64_t     alignBytes  = kGgttPageSize;
    uint64_t     cpuPhysAddr = 0;                 // CPU physical address (RAM)
    void        *cpuVirtAddr = nullptr;           // CPU virtual address (kernel mapping)
    uint64_t     ggttOffset  = kInvalidGgttOffset; // GPU virtual address in GGTT
    uint32_t     ggttAllocId = 0;
    uint32_t     refCount    = 0;
    MemoryDomain domain      = MemoryDomain::SystemMemory;
    MemoryUsage  usage       = MemoryUsage::Surface;
    uint32_t     flags       = MemFlags::None;
    bool         ggttMapped  = false;
    bool         allocated   = false;
};

// Manages GPU-usable system memory objects, reference counts, budgets, and GGTT binding.
class IntelXeMemoryManager {
public:
    IntelXeMemoryManager() = default;
    ~IntelXeMemoryManager();

    IntelXeMemoryManager(const IntelXeMemoryManager &) = delete;
    IntelXeMemoryManager &operator=(const IntelXeMemoryManager &) = delete;

    bool initialize(uint64_t budgetBytes = kDefaultGraphicsBudgetBytes,
                    IntelXeGGTT *ggtt = nullptr);
    void shutdown();
    // Intentionally retain backing descriptors if hardware may still scan them out.
    void abandonAndPinAll();

    bool isInitialized() const { return fInitialized; }
    uint64_t budgetBytes() const { return fBudgetBytes; }
    uint64_t allocatedBytes() const { return fAllocatedBytes; }
    size_t activeObjectCount() const { return fActiveCount; }
    IntelXeGGTT *ggtt() const { return fGgtt; }

    bool allocate(uint64_t sizeBytes, uint64_t alignBytes, MemoryUsage usage,
                  uint32_t flags, uint32_t &outId);
    bool retain(uint32_t id);
    bool release(uint32_t id);

    bool mapToGgtt(uint32_t id, GgttCachePolicy cache, uint64_t alignBytes = kGgttPageSize);
    bool unmapFromGgtt(uint32_t id);

    const GpuMemoryObject *getObject(uint32_t id) const;
    uint64_t getPagePhysAddr(uint32_t id, uint32_t pageIndex) const;
    bool flushCpuCache(uint32_t id) const;
    bool flushCpuCacheRange(uint32_t id, uint64_t offset, uint64_t size) const;

    // Host test helpers (no effect on KERNEL hardware paths)
    void setSimulateAllocFailure(bool fail) { fSimulateAllocFailure = fail; }
    void setSimulatedPhysBase(uint64_t physBase) { fSimPhysCursor = physBase; }

private:
    struct Slot {
        GpuMemoryObject obj {};
#ifdef KERNEL
        IOBufferMemoryDescriptor *descriptor = nullptr;
#else
        void *hostBacking = nullptr;
#endif
    };

    Slot *findSlot(uint32_t id);
    const Slot *findSlotConst(uint32_t id) const;
    void destroySlot(Slot &slot);
    static bool alignUpPage(uint64_t sizeBytes, uint64_t &outAligned);
    static bool isPowerOfTwo(uint64_t val);

    Slot         fSlots[kMaxMemoryObjects] {};
    IntelXeGGTT *fGgtt                 = nullptr;
    uint64_t     fBudgetBytes          = 0;
    uint64_t     fAllocatedBytes       = 0;
    uint64_t     fSimPhysCursor        = 0x0000000100000000ULL; // 4 GB mark for host mocks
    size_t       fActiveCount          = 0;
    uint32_t     fNextId               = 1;
    bool         fInitialized          = false;
    bool         fSimulateAllocFailure = false;
};

} // namespace IntelXe
