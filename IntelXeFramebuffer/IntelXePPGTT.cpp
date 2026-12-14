#include "IntelXePPGTT.hpp"

#ifdef KERNEL
#include <IOKit/IOLib.h>
#include <string.h>
#else
#include <stdlib.h>
#include <string.h>
#endif

namespace IntelXe {

namespace {

inline void *allocZeroedBytes(size_t bytes) {
#ifdef KERNEL
    void *p = IOMalloc(bytes);
    if (p) {
        bzero(p, bytes);
    }
    return p;
#else
    return calloc(1, bytes);
#endif
}

inline void freeBytes(void *ptr, size_t bytes) {
    if (!ptr) {
        return;
    }
#ifdef KERNEL
    IOFree(ptr, bytes);
#else
    (void)bytes;
    free(ptr);
#endif
}

} // namespace

uint64_t IntelXePPGTT::pteFlagsForPolicy(PpgttCachePolicy policy) {
    uint64_t flags = kPtePresent | kPteWritable;
    const uint8_t pat = static_cast<uint8_t>(policy) & 0x07U;
    if (pat & 0x01U) { flags |= kGgttPtePatBit0; }
    if (pat & 0x02U) { flags |= kGgttPtePatBit1; }
    if (pat & 0x04U) { flags |= kGgttPtePatBit2; }
    return flags;
}

IntelXePPGTT::~IntelXePPGTT() {
    shutdown();
}

bool IntelXePPGTT::initialize(IntelXeMemoryManager *memMgr) {
    shutdown();
    if (!memMgr || !memMgr->isInitialized()) {
        return false;
    }

    uint32_t rootMemId = 0;
    if (!memMgr->allocate(static_cast<uint64_t>(kRootPages) * kGgttPageSize,
                          kGgttPageSize,
                          MemoryUsage::Scratch,
                          MemFlags::CpuVisible | MemFlags::GpuVisible,
                          rootMemId)) {
        return false;
    }

    const GpuMemoryObject *obj = memMgr->getObject(rootMemId);
    if (!obj || !obj->cpuVirtAddr) {
        memMgr->release(rootMemId);
        return false;
    }
    memset(obj->cpuVirtAddr, 0, static_cast<size_t>(obj->sizeBytes));

    const uint64_t pml4Phys = memMgr->getPagePhysAddr(rootMemId, 0U);
    const uint64_t pdptPhys = memMgr->getPagePhysAddr(rootMemId, 1U);
    if (pml4Phys == 0 || pdptPhys == 0) {
        memMgr->release(rootMemId);
        return false;
    }

    uint64_t pdPhys[4] {};
    for (uint32_t g = 0; g < 4U; ++g) {
        pdPhys[g] = memMgr->getPagePhysAddr(rootMemId, 2U + g);
        if (pdPhys[g] == 0) {
            memMgr->release(rootMemId);
            return false;
        }
    }

    uint64_t *vaBitmap = static_cast<uint64_t *>(
        allocZeroedBytes(static_cast<size_t>(kUserVaBitmapWords) * sizeof(uint64_t)));
    if (!vaBitmap) {
        memMgr->release(rootMemId);
        return false;
    }

    uint8_t *baseVa = static_cast<uint8_t *>(obj->cpuVirtAddr);
    uint64_t *pml4  = reinterpret_cast<uint64_t *>(baseVa + 0U * kGgttPageSize);
    uint64_t *pdpt  = reinterpret_cast<uint64_t *>(baseVa + 1U * kGgttPageSize);

    // Wire PML4[0] -> PDPT, and PDPT[0..3] -> PD[0..3] (covering 0 .. 4 GB GPU VA)
    pml4[0] = (pdptPhys & kGgttPteAddrMask) | kPdeFlags;
    for (uint32_t g = 0; g < 4U; ++g) {
        pdpt[g] = (pdPhys[g] & kGgttPteAddrMask) | kPdeFlags;
        fPdPhys[g] = pdPhys[g];
    }

    if (!memMgr->flushCpuCache(rootMemId)) {
        freeBytes(vaBitmap, static_cast<size_t>(kUserVaBitmapWords) * sizeof(uint64_t));
        memMgr->release(rootMemId);
        return false;
    }

    fMemMgr           = memMgr;
    fRootMemId        = rootMemId;
    fPml4Phys         = pml4Phys;
    fPdptPhys         = pdptPhys;
    fVaBitmap         = vaBitmap;
    for (uint32_t i = 0; i < kMaxPdEntries; ++i) {
        fPdToPtSlot[i] = -1;
    }
    for (uint32_t i = 0; i < kMaxPtPages; ++i) {
        fPtPhys[i] = 0;
        fPtActiveEntries[i] = 0;
    }
    for (uint32_t c = 0; c < kMaxPtChunks; ++c) {
        fPtChunkMemIds[c] = 0;
        fPtChunkVirt[c] = nullptr;
    }
    fNextPtIdx        = 0;
    fTotalMappedPages = 0;
    fVaSearchHintWord = 0;
    fInitialized      = true;
    return true;
}

void IntelXePPGTT::shutdown() {
    if (fMemMgr && fMemMgr->isInitialized()) {
        for (uint32_t c = 0; c < kMaxPtChunks; ++c) {
            if (fPtChunkMemIds[c] != 0) {
                fMemMgr->release(fPtChunkMemIds[c]);
                fPtChunkMemIds[c] = 0;
                fPtChunkVirt[c] = nullptr;
            }
        }
        if (fRootMemId != 0) {
            fMemMgr->release(fRootMemId);
        }
    }
    if (fVaBitmap) {
        freeBytes(fVaBitmap, static_cast<size_t>(kUserVaBitmapWords) * sizeof(uint64_t));
        fVaBitmap = nullptr;
    }
    fMemMgr    = nullptr;
    fRootMemId = 0;
    fPml4Phys  = 0;
    fPdptPhys  = 0;
    for (uint32_t g = 0; g < 4U; ++g) {
        fPdPhys[g] = 0;
    }
    for (uint32_t i = 0; i < kMaxPtPages; ++i) {
        fPtPhys[i] = 0;
        fPtActiveEntries[i] = 0;
    }
    for (uint32_t i = 0; i < kMaxPdEntries; ++i) {
        fPdToPtSlot[i] = -1;
    }
    for (uint32_t c = 0; c < kMaxPtChunks; ++c) {
        fPtChunkMemIds[c] = 0;
        fPtChunkVirt[c] = nullptr;
    }
    fNextPtIdx        = 0;
    fTotalMappedPages = 0;
    fVaSearchHintWord = 0;
    fInitialized      = false;
}

bool IntelXePPGTT::ensurePtChunkAllocated(uint32_t chunkIdx) {
    if (chunkIdx >= kMaxPtChunks || !fMemMgr || !fMemMgr->isInitialized()) {
        return false;
    }
    if (fPtChunkMemIds[chunkIdx] != 0) {
        return fPtChunkVirt[chunkIdx] != nullptr;
    }

    uint32_t chunkMemId = 0;
    if (!fMemMgr->allocate(static_cast<uint64_t>(kPtChunkPages) * kGgttPageSize,
                           kGgttPageSize,
                           MemoryUsage::Scratch,
                           MemFlags::CpuVisible | MemFlags::GpuVisible,
                           chunkMemId)) {
        return false;
    }
    const GpuMemoryObject *obj = fMemMgr->getObject(chunkMemId);
    if (!obj || !obj->cpuVirtAddr) {
        fMemMgr->release(chunkMemId);
        return false;
    }
    memset(obj->cpuVirtAddr, 0, static_cast<size_t>(obj->sizeBytes));

    const uint32_t baseSlot = chunkIdx * kPtChunkPages;
    for (uint32_t i = 0; i < kPtChunkPages; ++i) {
        const uint64_t phys = fMemMgr->getPagePhysAddr(chunkMemId, i);
        if (phys == 0 || !IntelXeGGTT::isValidPhysAddr(phys)) {
            for (uint32_t j = 0; j < i; ++j) {
                fPtPhys[baseSlot + j] = 0;
            }
            fMemMgr->release(chunkMemId);
            return false;
        }
        fPtPhys[baseSlot + i] = phys;
    }

    if (!fMemMgr->flushCpuCache(chunkMemId)) {
        for (uint32_t i = 0; i < kPtChunkPages; ++i) {
            fPtPhys[baseSlot + i] = 0;
        }
        fMemMgr->release(chunkMemId);
        return false;
    }

    fPtChunkMemIds[chunkIdx] = chunkMemId;
    fPtChunkVirt[chunkIdx]   = static_cast<uint64_t *>(obj->cpuVirtAddr);
    return true;
}

uint64_t *IntelXePPGTT::getPtTable(uint32_t ptSlot) const {
    if (ptSlot >= kMaxPtPages) {
        return nullptr;
    }
    const uint32_t chunkIdx = ptSlot / kPtChunkPages;
    const uint32_t inChunk  = ptSlot % kPtChunkPages;
    uint64_t *base = fPtChunkVirt[chunkIdx];
    if (!base) {
        return nullptr;
    }
    return base + static_cast<size_t>(inChunk) * 512U;
}

void IntelXePPGTT::flushPtSlotCache(uint32_t ptSlot) const {
    if (!fMemMgr || ptSlot >= kMaxPtPages) {
        return;
    }
    const uint32_t chunkIdx = ptSlot / kPtChunkPages;
    const uint32_t inChunk  = ptSlot % kPtChunkPages;
    if (fPtChunkMemIds[chunkIdx] != 0) {
        (void)fMemMgr->flushCpuCacheRange(
            fPtChunkMemIds[chunkIdx],
            static_cast<uint64_t>(inChunk) * kGgttPageSize,
            kGgttPageSize);
    }
}

int32_t IntelXePPGTT::acquirePtSlotForPd(uint32_t pdIdx) {
    if (pdIdx >= kMaxPdEntries) {
        return -1;
    }
    if (fPdToPtSlot[pdIdx] >= 0) {
        return static_cast<int32_t>(fPdToPtSlot[pdIdx]);
    }
    if (fNextPtIdx >= kMaxPtPages) {
        return -1;
    }
    const uint32_t slot = fNextPtIdx;
    const uint32_t chunkIdx = slot / kPtChunkPages;
    if (!ensurePtChunkAllocated(chunkIdx)) {
        return -1;
    }
    ++fNextPtIdx;
    fPdToPtSlot[pdIdx] = static_cast<int16_t>(slot);
    uint64_t *pt = getPtTable(slot);
    if (pt) {
        memset(pt, 0, static_cast<size_t>(kGgttPageSize));
    }
    return static_cast<int32_t>(slot);
}

bool IntelXePPGTT::mapPhysicalPages4K(uint64_t gpuVaBase,
                                      const uint64_t *physAddrs,
                                      uint32_t pageCount,
                                      PpgttCachePolicy policy) {
    if (!fInitialized || !fMemMgr || !physAddrs || pageCount == 0 ||
        pageCount > (kMaxPtPages * 512U)) {
        return false;
    }
    if ((gpuVaBase & (kGgttPageSize - 1ULL)) != 0ULL || gpuVaBase < kGgttPageSize) {
        return false;
    }
    const uint64_t sizeBytes = static_cast<uint64_t>(pageCount) << kGgttPageShift;
    if (gpuVaBase >= kMaxVaBytes || sizeBytes > (kMaxVaBytes - gpuVaBase)) {
        return false;
    }

    for (uint32_t page = 0; page < pageCount; ++page) {
        if (physAddrs[page] == 0 || !IntelXeGGTT::isValidPhysAddr(physAddrs[page])) {
            return false;
        }
    }

    const GpuMemoryObject *rootObj = fMemMgr->getObject(fRootMemId);
    if (!rootObj || !rootObj->cpuVirtAddr) {
        return false;
    }
    uint8_t *rootBase = static_cast<uint8_t *>(rootObj->cpuVirtAddr);

    // Preflight: verify no target PTE is already mapped and ensure enough PT slots exist.
    const uint32_t firstPd = static_cast<uint32_t>((gpuVaBase >> 21U) & 0x7FFU);
    const uint32_t lastPd  = static_cast<uint32_t>(((gpuVaBase + sizeBytes - 1ULL) >> 21U) & 0x7FFU);
    uint32_t newPtsNeeded = 0;
    for (uint32_t pdIdx = firstPd; pdIdx <= lastPd; ++pdIdx) {
        if (fPdToPtSlot[pdIdx] < 0) {
            ++newPtsNeeded;
        } else {
            const uint32_t ptSlot = static_cast<uint32_t>(fPdToPtSlot[pdIdx]);
            const uint64_t *pt = getPtTable(ptSlot);
            if (!pt) {
                return false;
            }
        }
    }
    if (newPtsNeeded > (kMaxPtPages - fNextPtIdx)) {
        return false;
    }

    for (uint32_t page = 0; page < pageCount; ++page) {
        const uint64_t va = gpuVaBase + (static_cast<uint64_t>(page) << kGgttPageShift);
        const uint32_t pdIdx = static_cast<uint32_t>((va >> 21U) & 0x7FFU);
        const uint32_t ptIdx = static_cast<uint32_t>((va >> 12U) & 0x1FFU);
        if (fPdToPtSlot[pdIdx] >= 0) {
            const uint64_t *pt = getPtTable(static_cast<uint32_t>(fPdToPtSlot[pdIdx]));
            if (!pt || pt[ptIdx] != 0ULL) {
                return false;
            }
        }
    }

    // Ensure all needed PT chunks/slots are allocated before mutating PDEs/PTEs.
    for (uint32_t pdIdx = firstPd; pdIdx <= lastPd; ++pdIdx) {
        if (acquirePtSlotForPd(pdIdx) < 0) {
            return false;
        }
    }

    const uint64_t pteFlags = pteFlagsForPolicy(policy);
    bool pdDirty = false;
    for (uint32_t page = 0; page < pageCount; ++page) {
        const uint64_t va = gpuVaBase + (static_cast<uint64_t>(page) << kGgttPageShift);
        const uint32_t pdIdx = static_cast<uint32_t>((va >> 21U) & 0x7FFU);
        const uint32_t ptIdx = static_cast<uint32_t>((va >> 12U) & 0x1FFU);
        const uint32_t ptSlot = static_cast<uint32_t>(fPdToPtSlot[pdIdx]);
        uint64_t *pt = getPtTable(ptSlot);
        pt[ptIdx] = (physAddrs[page] & kGgttPteAddrMask) | pteFlags;
        ++fPtActiveEntries[ptSlot];
        ++fTotalMappedPages;

        const uint32_t pdGroup = pdIdx >> 9U;
        const uint32_t pdEntry = pdIdx & 0x1FFU;
        uint64_t *pd = reinterpret_cast<uint64_t *>(rootBase + (2U + pdGroup) * kGgttPageSize);
        const uint64_t expectedPde = (fPtPhys[ptSlot] & kGgttPteAddrMask) | kPdeFlags;
        if (pd[pdEntry] != expectedPde) {
            pd[pdEntry] = expectedPde;
            pdDirty = true;
        }
    }

    bool flushOk = true;
    for (uint32_t pdIdx = firstPd; pdIdx <= lastPd; ++pdIdx) {
        flushPtSlotCache(static_cast<uint32_t>(fPdToPtSlot[pdIdx]));
    }
    if (pdDirty) {
        flushOk = fMemMgr->flushCpuCache(fRootMemId);
    }
    if (!flushOk) {
        (void)unmapRange4K(gpuVaBase, pageCount);
        return false;
    }
    return true;
}

bool IntelXePPGTT::unmapRange4K(uint64_t gpuVaBase, uint32_t pageCount) {
    if (!fInitialized || !fMemMgr || pageCount == 0 ||
        pageCount > (kMaxPtPages * 512U)) {
        return false;
    }
    if ((gpuVaBase & (kGgttPageSize - 1ULL)) != 0ULL || gpuVaBase < kGgttPageSize) {
        return false;
    }
    const uint64_t sizeBytes = static_cast<uint64_t>(pageCount) << kGgttPageShift;
    if (gpuVaBase >= kMaxVaBytes || sizeBytes > (kMaxVaBytes - gpuVaBase)) {
        return false;
    }

    const GpuMemoryObject *rootObj = fMemMgr->getObject(fRootMemId);
    if (!rootObj || !rootObj->cpuVirtAddr) {
        return false;
    }
    uint8_t *rootBase = static_cast<uint8_t *>(rootObj->cpuVirtAddr);

    // Preflight every page in range before clearing anything.
    for (uint32_t page = 0; page < pageCount; ++page) {
        const uint64_t va = gpuVaBase + (static_cast<uint64_t>(page) << kGgttPageShift);
        const uint32_t pdIdx = static_cast<uint32_t>((va >> 21U) & 0x7FFU);
        const uint32_t ptIdx = static_cast<uint32_t>((va >> 12U) & 0x1FFU);
        if (fPdToPtSlot[pdIdx] < 0) {
            return false;
        }
        const uint32_t ptSlot = static_cast<uint32_t>(fPdToPtSlot[pdIdx]);
        const uint64_t *pt = getPtTable(ptSlot);
        if (!pt || pt[ptIdx] == 0ULL || fPtActiveEntries[ptSlot] == 0U) {
            return false;
        }
    }

    const uint32_t firstPd = static_cast<uint32_t>((gpuVaBase >> 21U) & 0x7FFU);
    const uint32_t lastPd  = static_cast<uint32_t>(((gpuVaBase + sizeBytes - 1ULL) >> 21U) & 0x7FFU);

    bool pdDirty = false;
    for (uint32_t page = 0; page < pageCount; ++page) {
        const uint64_t va = gpuVaBase + (static_cast<uint64_t>(page) << kGgttPageShift);
        const uint32_t pdIdx = static_cast<uint32_t>((va >> 21U) & 0x7FFU);
        const uint32_t ptIdx = static_cast<uint32_t>((va >> 12U) & 0x1FFU);
        const uint32_t ptSlot = static_cast<uint32_t>(fPdToPtSlot[pdIdx]);
        uint64_t *pt = getPtTable(ptSlot);
        pt[ptIdx] = 0ULL;
        --fPtActiveEntries[ptSlot];
        if (fTotalMappedPages > 0U) {
            --fTotalMappedPages;
        }
        if (fPtActiveEntries[ptSlot] == 0U) {
            const uint32_t pdGroup = pdIdx >> 9U;
            const uint32_t pdEntry = pdIdx & 0x1FFU;
            uint64_t *pd = reinterpret_cast<uint64_t *>(rootBase + (2U + pdGroup) * kGgttPageSize);
            if (pd[pdEntry] != 0ULL) {
                pd[pdEntry] = 0ULL;
                pdDirty = true;
            }
        }
    }

    for (uint32_t pdIdx = firstPd; pdIdx <= lastPd; ++pdIdx) {
        flushPtSlotCache(static_cast<uint32_t>(fPdToPtSlot[pdIdx]));
    }
    if (pdDirty) {
        return fMemMgr->flushCpuCache(fRootMemId);
    }
    return true;
}

bool IntelXePPGTT::testBitmapBit(uint32_t bitIdx) const {
    if (!fVaBitmap || bitIdx >= kUserVaTotalPages) {
        return true;
    }
    return (fVaBitmap[bitIdx >> 6U] & (1ULL << (bitIdx & 63U))) != 0ULL;
}

void IntelXePPGTT::setBitmapBit(uint32_t bitIdx, bool value) {
    if (!fVaBitmap || bitIdx >= kUserVaTotalPages) {
        return;
    }
    const uint64_t mask = (1ULL << (bitIdx & 63U));
    if (value) {
        fVaBitmap[bitIdx >> 6U] |= mask;
    } else {
        fVaBitmap[bitIdx >> 6U] &= ~mask;
    }
}

bool IntelXePPGTT::allocateVaRange(uint32_t pageCount, uint32_t alignPages, uint64_t &outGpuVa) {
    outGpuVa = 0ULL;
    if (!fInitialized || !fVaBitmap || pageCount == 0U) {
        return false;
    }
    const uint32_t effAlign = (alignPages == 0U) ? 1U : alignPages;
    if ((effAlign & (effAlign - 1U)) != 0U) {
        return false;
    }
    // Reserve 1 trailing 4 KB guard page after the allocation.
    if (pageCount > (kUserVaTotalPages - 1U)) {
        return false;
    }
    const uint32_t neededPages = pageCount + 1U;

    auto scanFrom = [&](uint32_t startPage, uint32_t endPage, uint64_t &foundVa) -> bool {
        uint32_t runStart = startPage;
        uint32_t runLen   = 0U;
        uint32_t p = startPage;
        while (p < endPage) {
            if (runLen == 0U) {
                // Align candidate start
                const uint32_t rem = p % effAlign;
                if (rem != 0U) {
                    const uint32_t step = effAlign - rem;
                    if (step > (endPage - p)) {
                        break;
                    }
                    p += step;
                }
                // Fast skip full 64-page words when word-aligned and all 1s
                if ((p & 63U) == 0U && p + 64U <= endPage && fVaBitmap[p >> 6U] == ~0ULL) {
                    p += 64U;
                    continue;
                }
                if (p >= endPage) {
                    break;
                }
                runStart = p;
            }
            if (!testBitmapBit(p)) {
                ++runLen;
                if (runLen == neededPages) {
                    for (uint32_t k = 0; k < neededPages; ++k) {
                        setBitmapBit(runStart + k, true);
                    }
                    fVaSearchHintWord = ((runStart + neededPages) >> 6U) % kUserVaBitmapWords;
                    foundVa = kUserVaPoolBase + (static_cast<uint64_t>(runStart) << kGgttPageShift);
                    return true;
                }
                ++p;
            } else {
                runLen = 0U;
                ++p;
            }
        }
        return false;
    };

    const uint32_t hintPage = fVaSearchHintWord << 6U;
    if (hintPage < kUserVaTotalPages && scanFrom(hintPage, kUserVaTotalPages, outGpuVa)) {
        return true;
    }
    if (hintPage > 0U && scanFrom(0U, kUserVaTotalPages, outGpuVa)) {
        return true;
    }
    return false;
}

bool IntelXePPGTT::freeVaRange(uint64_t gpuVa, uint32_t pageCount) {
    if (!fInitialized || !fVaBitmap || pageCount == 0U ||
        (gpuVa & (kGgttPageSize - 1ULL)) != 0ULL ||
        gpuVa < kUserVaPoolBase || gpuVa >= kUserVaPoolEnd) {
        return false;
    }
    const uint32_t startPage = static_cast<uint32_t>((gpuVa - kUserVaPoolBase) >> kGgttPageShift);
    if (pageCount > (kUserVaTotalPages - startPage - 1U)) {
        return false;
    }
    const uint32_t totalPages = pageCount + 1U;
    for (uint32_t k = 0; k < totalPages; ++k) {
        if (!testBitmapBit(startPage + k)) {
            return false;
        }
    }
    for (uint32_t k = 0; k < totalPages; ++k) {
        setBitmapBit(startPage + k, false);
    }
    const uint32_t word = startPage >> 6U;
    if (word < fVaSearchHintWord) {
        fVaSearchHintWord = word;
    }
    return true;
}

bool IntelXePPGTT::mapMemoryObject(uint64_t gpuVaBase,
                                   const IntelXeMemoryManager &memMgr,
                                   uint32_t memObjId,
                                   uint32_t pageCount,
                                   PpgttCachePolicy policy) {
    if (!fInitialized || !fMemMgr || &memMgr != fMemMgr ||
        !memMgr.isInitialized() || pageCount == 0) {
        return false;
    }
    // Stream in 256-page (1 MB) batches to avoid large stack/heap allocations in kernel.
    uint64_t batchPhys[256] {};
    uint32_t mapped = 0;
    while (mapped < pageCount) {
        const uint32_t chunk = ((pageCount - mapped) < 256U) ? (pageCount - mapped) : 256U;
        for (uint32_t i = 0; i < chunk; ++i) {
            batchPhys[i] = memMgr.getPagePhysAddr(memObjId, mapped + i);
            if (batchPhys[i] == 0) {
                if (mapped > 0) {
                    (void)unmapRange4K(gpuVaBase, mapped);
                }
                return false;
            }
        }
        const uint64_t chunkVa = gpuVaBase + (static_cast<uint64_t>(mapped) << kGgttPageShift);
        if (!mapPhysicalPages4K(chunkVa, batchPhys, chunk, policy)) {
            if (mapped > 0) {
                (void)unmapRange4K(gpuVaBase, mapped);
            }
            return false;
        }
        mapped += chunk;
    }
    return true;
}

bool IntelXePPGTT::mapPhysicalPages(uint64_t gpuVaBase,
                                    const uint64_t *physAddrs,
                                    uint32_t pageCount) {
    return mapPhysicalPages4K(gpuVaBase, physAddrs, pageCount, PpgttCachePolicy::Uncached);
}

bool IntelXePPGTT::unmapRange(uint64_t gpuVaBase, uint32_t pageCount) {
    return unmapRange4K(gpuVaBase, pageCount);
}

bool IntelXePPGTT::readMappedPte(uint64_t gpuVa, uint64_t &outPte) const {
    outPte = 0ULL;
    if (!fInitialized || (gpuVa & (kGgttPageSize - 1ULL)) != 0ULL || gpuVa >= kMaxVaBytes) {
        return false;
    }
    const uint32_t pdIdx = static_cast<uint32_t>((gpuVa >> 21U) & 0x7FFU);
    const uint32_t ptIdx = static_cast<uint32_t>((gpuVa >> 12U) & 0x1FFU);
    if (fPdToPtSlot[pdIdx] < 0) {
        return false;
    }
    const uint64_t *pt = getPtTable(static_cast<uint32_t>(fPdToPtSlot[pdIdx]));
    if (!pt || pt[ptIdx] == 0ULL) {
        return false;
    }
    outPte = pt[ptIdx];
    return true;
}

} // namespace IntelXe
