#pragma once

#include <stdint.h>
#include <stddef.h>
#include "IntelXeMemoryManager.hpp"

namespace IntelXe {

enum class PpgttCachePolicy : uint8_t {
    Uncached     = 0, // PAT=0 (UC)
    WriteCombine = 1, // PAT=1 (WC; unverified: PPAT not programmed by driver)
    WriteBack    = 3  // PAT=3 (WB / LLC; unverified: PPAT not programmed by driver)
};

// 48-bit 4-level PPGTT (PML4 -> PDPT[0..3] -> 4x PD -> lazy PT pool) for Tiger Lake (Gen12).
// Covers 4 GB GPU VA space (0x0000_0000 .. 0xFFFF_FFFF) with 4 KB page granularity
// and up to 2 GB of concurrently mapped PT pages (1024 PT pages allocated lazily in 16-page chunks).
class IntelXePPGTT {
public:
    static constexpr uint32_t kRootPages          = 6U;    // PML4 + PDPT + PD[0..3]
    static constexpr uint32_t kMaxPdEntries       = 2048U; // 4 x 512 x 2 MB = 4 GB
    static constexpr uint32_t kPtChunkPages       = 16U;   // 64 KB per lazy PT chunk
    static constexpr uint32_t kMaxPtChunks        = 64U;   // 64 * 16 = 1024 PT pages (2 GB active mapped VA)
    static constexpr uint32_t kMaxPtPages         = kPtChunkPages * kMaxPtChunks; // 1024 PT pages
    static constexpr uint64_t kMaxVaBytes         = 4ULL * 1024ULL * 1024ULL * 1024ULL; // 4 GB

    // Dynamic user-surface VA allocator pool: [256 MB .. 4 GB)
    static constexpr uint64_t kUserVaPoolBase     = 0x0000000010000000ULL;
    static constexpr uint64_t kUserVaPoolEnd      = kMaxVaBytes;
    static constexpr uint32_t kUserVaTotalPages   =
        static_cast<uint32_t>((kUserVaPoolEnd - kUserVaPoolBase) >> kGgttPageShift);
    static constexpr uint32_t kUserVaBitmapWords  = (kUserVaTotalPages + 63U) / 64U;

    static constexpr uint64_t kPtePresent         = (1ULL << 0);
    static constexpr uint64_t kPteWritable        = (1ULL << 1);
    static constexpr uint64_t kPdeFlags           = kPtePresent | kPteWritable;
    static constexpr uint64_t kPteUncached        = kPtePresent | kPteWritable; // PAT=0 (Uncached)

    IntelXePPGTT() = default;
    ~IntelXePPGTT();

    IntelXePPGTT(const IntelXePPGTT &) = delete;
    IntelXePPGTT &operator=(const IntelXePPGTT &) = delete;

    static uint64_t pteFlagsForPolicy(PpgttCachePolicy policy);

    bool initialize(IntelXeMemoryManager *memMgr);
    void shutdown();

    bool isInitialized() const { return fInitialized; }
    uint64_t pml4PhysAddr() const { return fPml4Phys; }
    uint32_t allocatedPtCount() const { return fNextPtIdx; }
    uint32_t activeMappedPageCount() const { return fTotalMappedPages; }

    // 4 KB-granularity map / unmap across the full 4 GB GPU VA space.
    bool mapPhysicalPages4K(uint64_t gpuVaBase,
                            const uint64_t *physAddrs,
                            uint32_t pageCount,
                            PpgttCachePolicy policy = PpgttCachePolicy::Uncached);
    bool unmapRange4K(uint64_t gpuVaBase, uint32_t pageCount);

    // Dynamic 4 KB VA range allocator with 1-page trailing guard page in [256 MB .. 4 GB).
    bool allocateVaRange(uint32_t pageCount, uint32_t alignPages, uint64_t &outGpuVa);
    bool freeVaRange(uint64_t gpuVa, uint32_t pageCount);

    // Compatibility wrappers for fixed 2 MB-aligned / object mappings.
    bool mapMemoryObject(uint64_t gpuVaBase,
                         const IntelXeMemoryManager &memMgr,
                         uint32_t memObjId,
                         uint32_t pageCount,
                         PpgttCachePolicy policy = PpgttCachePolicy::Uncached);
    bool mapPhysicalPages(uint64_t gpuVaBase,
                          const uint64_t *physAddrs,
                          uint32_t pageCount);
    bool unmapRange(uint64_t gpuVaBase, uint32_t pageCount);

    // Host/diagnostic helper: read back a mapped PTE value for verification.
    bool readMappedPte(uint64_t gpuVa, uint64_t &outPte) const;

private:
    bool ensurePtChunkAllocated(uint32_t chunkIdx);
    int32_t acquirePtSlotForPd(uint32_t pdIdx);
    void flushPtSlotCache(uint32_t ptSlot) const;
    uint64_t *getPtTable(uint32_t ptSlot) const;
    bool testBitmapBit(uint32_t bitIdx) const;
    void setBitmapBit(uint32_t bitIdx, bool value);

    IntelXeMemoryManager *fMemMgr             = nullptr;
    uint32_t              fRootMemId          = 0;
    uint64_t              fPml4Phys           = 0;
    uint64_t              fPdptPhys           = 0;
    uint64_t              fPdPhys[4] {};
    uint32_t              fPtChunkMemIds[kMaxPtChunks] {};
    uint64_t             *fPtChunkVirt[kMaxPtChunks] {};
    uint64_t              fPtPhys[kMaxPtPages] {};
    int16_t               fPdToPtSlot[kMaxPdEntries] {};
    uint16_t              fPtActiveEntries[kMaxPtPages] {};
    uint64_t             *fVaBitmap           = nullptr;
    uint32_t              fNextPtIdx          = 0;
    uint32_t              fTotalMappedPages   = 0;
    uint32_t              fVaSearchHintWord   = 0;
    bool                  fInitialized        = false;
};

} // namespace IntelXe
