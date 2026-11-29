#pragma once

#include <stdint.h>
#include <stddef.h>
#include "IntelXeMemoryManager.hpp"

namespace IntelXe {

// Stage H.3: 48-bit 4-level PPGTT (PML4 -> PDPT -> PD -> PT) for Intel Tiger Lake (Gen12).
// Allocates table pages from IntelXeMemoryManager and supports mapping GPU surfaces/buffers
// into a 48-bit Per-Process GTT address space (used by BCS0 2D Blitter and RCS0 3D Engine).
class IntelXePPGTT {
public:
    static constexpr uint32_t kMaxPtPages   = 16U; // Covers up to 32 MB (16 * 512 * 4 KB)
    static constexpr uint32_t kTotalPages   = 3U + kMaxPtPages; // PML4 + PDPT + PD + PT[0..15]
    static constexpr uint64_t kPtePresent   = (1ULL << 0);
    static constexpr uint64_t kPteWritable  = (1ULL << 1);
    static constexpr uint64_t kPdeFlags     = kPtePresent | kPteWritable;
    static constexpr uint64_t kPteUncached  = kPtePresent | kPteWritable; // PAT=0 (Uncached)

    IntelXePPGTT() = default;
    ~IntelXePPGTT();

    IntelXePPGTT(const IntelXePPGTT &) = delete;
    IntelXePPGTT &operator=(const IntelXePPGTT &) = delete;

    bool initialize(IntelXeMemoryManager *memMgr);
    void shutdown();

    bool isInitialized() const { return fInitialized; }
    uint64_t pml4PhysAddr() const { return fPml4Phys; }

    // Maps `pageCount` 4 KB pages of `memObjId` at 2 MB-aligned `gpuVaBase` (< 1 GB, PD entries 0..511).
    bool mapMemoryObject(uint64_t gpuVaBase,
                         const IntelXeMemoryManager &memMgr,
                         uint32_t memObjId,
                         uint32_t pageCount);

private:
    IntelXeMemoryManager *fMemMgr       = nullptr;
    uint32_t              fTableMemId   = 0;
    uint64_t              fPml4Phys     = 0;
    uint64_t              fPdptPhys     = 0;
    uint64_t              fPdPhys       = 0;
    uint64_t              fPtPhys[kMaxPtPages] {};
    uint32_t              fNextPtIdx    = 0;
    bool                  fInitialized  = false;
};

} // namespace IntelXe
