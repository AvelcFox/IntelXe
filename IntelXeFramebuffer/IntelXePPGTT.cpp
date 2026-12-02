#include "IntelXePPGTT.hpp"

#ifdef KERNEL
#include <string.h>
#else
#include <string.h>
#endif

namespace IntelXe {

IntelXePPGTT::~IntelXePPGTT() {
    shutdown();
}

bool IntelXePPGTT::initialize(IntelXeMemoryManager *memMgr) {
    shutdown();
    if (!memMgr || !memMgr->isInitialized()) {
        return false;
    }

    uint32_t memId = 0;
    if (!memMgr->allocate(static_cast<uint64_t>(kTotalPages) * kGgttPageSize,
                          kGgttPageSize,
                          MemoryUsage::Scratch,
                          MemFlags::CpuVisible | MemFlags::GpuVisible,
                          memId)) {
        return false;
    }

    const GpuMemoryObject *obj = memMgr->getObject(memId);
    if (!obj || !obj->cpuVirtAddr) {
        memMgr->release(memId);
        return false;
    }
    memset(obj->cpuVirtAddr, 0, static_cast<size_t>(obj->sizeBytes));

    const uint64_t pml4Phys = memMgr->getPagePhysAddr(memId, 0U);
    const uint64_t pdptPhys = memMgr->getPagePhysAddr(memId, 1U);
    const uint64_t pdPhys   = memMgr->getPagePhysAddr(memId, 2U);
    if (pml4Phys == 0 || pdptPhys == 0 || pdPhys == 0) {
        memMgr->release(memId);
        return false;
    }

    for (uint32_t i = 0; i < kMaxPtPages; ++i) {
        fPtPhys[i] = memMgr->getPagePhysAddr(memId, 3U + i);
        if (fPtPhys[i] == 0) {
            memMgr->release(memId);
            return false;
        }
    }

    uint8_t *baseVa = static_cast<uint8_t *>(obj->cpuVirtAddr);
    uint64_t *pml4  = reinterpret_cast<uint64_t *>(baseVa + 0U * kGgttPageSize);
    uint64_t *pdpt  = reinterpret_cast<uint64_t *>(baseVa + 1U * kGgttPageSize);

    // Wire PML4[0] -> PDPT, PDPT[0] -> PD (covers GPU VA 0 .. 1 GB)
    pml4[0] = (pdptPhys & kGgttPteAddrMask) | kPdeFlags;
    pdpt[0] = (pdPhys   & kGgttPteAddrMask) | kPdeFlags;

    if (!memMgr->flushCpuCache(memId)) {
        memMgr->release(memId);
        return false;
    }

    fMemMgr      = memMgr;
    fTableMemId  = memId;
    fPml4Phys    = pml4Phys;
    fPdptPhys    = pdptPhys;
    fPdPhys      = pdPhys;
    for (uint32_t i = 0; i < 512U; ++i) {
        fPdToPtSlot[i] = -1;
        fPdMappedPages[i] = 0;
    }
    fNextPtIdx   = 0;
    fInitialized = true;
    return true;
}

void IntelXePPGTT::shutdown() {
    if (fMemMgr && fMemMgr->isInitialized() && fTableMemId != 0) {
        fMemMgr->release(fTableMemId);
    }
    fMemMgr      = nullptr;
    fTableMemId  = 0;
    fPml4Phys    = 0;
    fPdptPhys    = 0;
    fPdPhys      = 0;
    for (uint32_t i = 0; i < kMaxPtPages; ++i) {
        fPtPhys[i] = 0;
    }
    for (uint32_t i = 0; i < 512U; ++i) {
        fPdToPtSlot[i] = -1;
        fPdMappedPages[i] = 0;
    }
    fNextPtIdx   = 0;
    fInitialized = false;
}

bool IntelXePPGTT::mapMemoryObject(uint64_t gpuVaBase,
                                   const IntelXeMemoryManager &memMgr,
                                   uint32_t memObjId,
                                   uint32_t pageCount) {
    if (!fInitialized || !fMemMgr || &memMgr != fMemMgr ||
        !memMgr.isInitialized() || pageCount == 0 ||
        pageCount > (kMaxPtPages * 512U)) {
        return false;
    }
    // Require 2 MB alignment and < 1 GB VA (single PD table)
    static constexpr uint64_t k2Mb = 2ULL * 1024ULL * 1024ULL;
    static constexpr uint64_t k1Gb = 1024ULL * 1024ULL * 1024ULL;
    if ((gpuVaBase & (k2Mb - 1ULL)) != 0ULL) {
        return false;
    }
    const uint64_t sizeBytes = static_cast<uint64_t>(pageCount) << kGgttPageShift;
    if (gpuVaBase >= k1Gb || sizeBytes > (k1Gb - gpuVaBase)) {
        return false;
    }

    const uint32_t neededPts = (pageCount + 511U) / 512U;

    const GpuMemoryObject *tblObj = fMemMgr->getObject(fTableMemId);
    if (!tblObj || !tblObj->cpuVirtAddr) {
        return false;
    }
    uint8_t *baseVa = static_cast<uint8_t *>(tblObj->cpuVirtAddr);
    uint64_t *pd    = reinterpret_cast<uint64_t *>(baseVa + 2U * kGgttPageSize);

    const uint32_t startPdIdx = static_cast<uint32_t>((gpuVaBase >> 21U) & 0x1FFU);
    if (neededPts > (512U - startPdIdx)) {
        return false;
    }

    // Validate the complete physical-page range before publishing any PDE/PTE.
    // A failed map must not leave stale GPU mappings to a partially mapped object.
    for (uint32_t page = 0; page < pageCount; ++page) {
        const uint64_t phys = memMgr.getPagePhysAddr(memObjId, page);
        if (phys == 0 || !IntelXeGGTT::isValidPhysAddr(phys)) {
            return false;
        }
    }

    // Preflight every target PDE before changing any page-table memory.
    // A zero PDE with a remembered PT slot is a previously unmapped region;
    // reuse that slot instead of monotonically consuming the PT pool.
    uint32_t newPtsRequired = 0;
    for (uint32_t ptRel = 0; ptRel < neededPts; ++ptRel) {
        const uint32_t pdIdx = startPdIdx + ptRel;
        if (pd[pdIdx] != 0ULL) {
            return false;
        }
        const int16_t rememberedSlot = fPdToPtSlot[pdIdx];
        if (fPdMappedPages[pdIdx] != 0U) {
            return false;
        }
        if (rememberedSlot < 0) {
            ++newPtsRequired;
        } else if (static_cast<uint32_t>(rememberedSlot) >= fNextPtIdx ||
                   static_cast<uint32_t>(rememberedSlot) >= kMaxPtPages) {
            return false;
        }
    }
    if (newPtsRequired > (kMaxPtPages - fNextPtIdx)) {
        return false;
    }

    for (uint32_t ptRel = 0; ptRel < neededPts; ++ptRel) {
        const uint32_t pdIdx = startPdIdx + ptRel;
        uint32_t ptSlot = 0;
        if (fPdToPtSlot[pdIdx] >= 0) {
            ptSlot = static_cast<uint32_t>(fPdToPtSlot[pdIdx]);
        } else {
            ptSlot = fNextPtIdx++;
            fPdToPtSlot[pdIdx] = static_cast<int16_t>(ptSlot);
        }

        uint64_t *pt = reinterpret_cast<uint64_t *>(baseVa + (3U + ptSlot) * kGgttPageSize);
        memset(pt, 0, static_cast<size_t>(kGgttPageSize));

        const uint32_t pageOffset = ptRel * 512U;
        const uint32_t countInPt  = ((pageCount - pageOffset) < 512U) ? (pageCount - pageOffset) : 512U;
        for (uint32_t e = 0; e < countInPt; ++e) {
            const uint64_t phys = memMgr.getPagePhysAddr(memObjId, pageOffset + e);
            pt[e] = (phys & kGgttPteAddrMask) | kPteUncached;
        }

        pd[pdIdx] = (fPtPhys[ptSlot] & kGgttPteAddrMask) | kPdeFlags;
        fPdMappedPages[pdIdx] = static_cast<uint16_t>(countInPt);
    }
    if (!fMemMgr->flushCpuCache(fTableMemId)) {
        for (uint32_t ptRel = 0; ptRel < neededPts; ++ptRel) {
            const uint32_t pdIdx = startPdIdx + ptRel;
            const uint32_t ptSlot = static_cast<uint32_t>(fPdToPtSlot[pdIdx]);
            uint64_t *pt = reinterpret_cast<uint64_t *>(baseVa + (3U + ptSlot) * kGgttPageSize);
            memset(pt, 0, static_cast<size_t>(kGgttPageSize));
            pd[pdIdx] = 0ULL;
            fPdMappedPages[pdIdx] = 0U;
        }
        (void)fMemMgr->flushCpuCache(fTableMemId);
        return false;
    }
    return true;
}

bool IntelXePPGTT::mapPhysicalPages(uint64_t gpuVaBase,
                                    const uint64_t *physAddrs,
                                    uint32_t pageCount) {
    if (!fInitialized || !fMemMgr || !physAddrs || pageCount == 0 ||
        pageCount > (kMaxPtPages * 512U)) {
        return false;
    }
    static constexpr uint64_t k2Mb = 2ULL * 1024ULL * 1024ULL;
    static constexpr uint64_t k1Gb = 1024ULL * 1024ULL * 1024ULL;
    if ((gpuVaBase & (k2Mb - 1ULL)) != 0ULL) {
        return false;
    }
    const uint64_t sizeBytes = static_cast<uint64_t>(pageCount) << kGgttPageShift;
    if (gpuVaBase >= k1Gb || sizeBytes > (k1Gb - gpuVaBase)) {
        return false;
    }

    const uint32_t neededPts  = (pageCount + 511U) / 512U;
    const uint32_t startPdIdx = static_cast<uint32_t>((gpuVaBase >> 21U) & 0x1FFU);
    if (neededPts > (512U - startPdIdx)) {
        return false;
    }

    for (uint32_t page = 0; page < pageCount; ++page) {
        if (physAddrs[page] == 0 || !IntelXeGGTT::isValidPhysAddr(physAddrs[page])) {
            return false;
        }
    }

    const GpuMemoryObject *tblObj = fMemMgr->getObject(fTableMemId);
    if (!tblObj || !tblObj->cpuVirtAddr) {
        return false;
    }
    uint8_t *baseVa = static_cast<uint8_t *>(tblObj->cpuVirtAddr);
    uint64_t *pd    = reinterpret_cast<uint64_t *>(baseVa + 2U * kGgttPageSize);

    // A PT page belongs to one complete 2 MB VA region. Do not silently
    // replace an existing mapping: doing so could invalidate another surface
    // that happens to occupy a different part of the same PT page.
    uint32_t newPtsRequired = 0;
    for (uint32_t ptRel = 0; ptRel < neededPts; ++ptRel) {
        const uint32_t pdIdx = startPdIdx + ptRel;
        if (pd[pdIdx] != 0ULL) {
            return false;
        }
        const int16_t rememberedSlot = fPdToPtSlot[pdIdx];
        if (fPdMappedPages[pdIdx] != 0U) {
            return false;
        }
        if (rememberedSlot < 0) {
            ++newPtsRequired;
        } else if (static_cast<uint32_t>(rememberedSlot) >= fNextPtIdx ||
                   static_cast<uint32_t>(rememberedSlot) >= kMaxPtPages) {
            return false;
        }
    }
    if (newPtsRequired > (kMaxPtPages - fNextPtIdx)) {
        return false;
    }

    for (uint32_t ptRel = 0; ptRel < neededPts; ++ptRel) {
        const uint32_t pdIdx = startPdIdx + ptRel;
        uint32_t ptSlot = 0;
        if (fPdToPtSlot[pdIdx] >= 0) {
            ptSlot = static_cast<uint32_t>(fPdToPtSlot[pdIdx]);
        } else {
            ptSlot = fNextPtIdx++;
            fPdToPtSlot[pdIdx] = static_cast<int16_t>(ptSlot);
        }

        uint64_t *pt = reinterpret_cast<uint64_t *>(baseVa + (3U + ptSlot) * kGgttPageSize);
        memset(pt, 0, static_cast<size_t>(kGgttPageSize));

        const uint32_t pageOffset = ptRel * 512U;
        const uint32_t countInPt  = ((pageCount - pageOffset) < 512U) ? (pageCount - pageOffset) : 512U;
        for (uint32_t e = 0; e < countInPt; ++e) {
            pt[e] = (physAddrs[pageOffset + e] & kGgttPteAddrMask) | kPteUncached;
        }

        pd[pdIdx] = (fPtPhys[ptSlot] & kGgttPteAddrMask) | kPdeFlags;
        fPdMappedPages[pdIdx] = static_cast<uint16_t>(countInPt);
    }

    if (!fMemMgr->flushCpuCache(fTableMemId)) {
        for (uint32_t ptRel = 0; ptRel < neededPts; ++ptRel) {
            const uint32_t pdIdx = startPdIdx + ptRel;
            const uint32_t ptSlot = static_cast<uint32_t>(fPdToPtSlot[pdIdx]);
            uint64_t *pt = reinterpret_cast<uint64_t *>(baseVa + (3U + ptSlot) * kGgttPageSize);
            memset(pt, 0, static_cast<size_t>(kGgttPageSize));
            pd[pdIdx] = 0ULL;
            fPdMappedPages[pdIdx] = 0U;
        }
        (void)fMemMgr->flushCpuCache(fTableMemId);
        return false;
    }
    return true;
}

bool IntelXePPGTT::unmapRange(uint64_t gpuVaBase, uint32_t pageCount) {
    if (!fInitialized || !fMemMgr || pageCount == 0 ||
        pageCount > (kMaxPtPages * 512U)) {
        return false;
    }
    static constexpr uint64_t k2Mb = 2ULL * 1024ULL * 1024ULL;
    static constexpr uint64_t k1Gb = 1024ULL * 1024ULL * 1024ULL;
    const uint64_t sizeBytes = static_cast<uint64_t>(pageCount) << kGgttPageShift;
    if ((gpuVaBase & (k2Mb - 1ULL)) != 0ULL ||
        gpuVaBase >= k1Gb || sizeBytes > (k1Gb - gpuVaBase)) {
        return false;
    }
    const uint32_t neededPts  = (pageCount + 511U) / 512U;
    const uint32_t startPdIdx = static_cast<uint32_t>((gpuVaBase >> 21U) & 0x1FFU);
    if (neededPts > (512U - startPdIdx)) {
        return false;
    }
    const GpuMemoryObject *tblObj = fMemMgr->getObject(fTableMemId);
    if (!tblObj || !tblObj->cpuVirtAddr) {
        return false;
    }
    uint8_t *baseVa = static_cast<uint8_t *>(tblObj->cpuVirtAddr);
    uint64_t *pd    = reinterpret_cast<uint64_t *>(baseVa + 2U * kGgttPageSize);

    // Validate the entire range before clearing any PTE. A stale or foreign
    // PDE must never cause us to erase a page table we do not own.
    for (uint32_t ptRel = 0; ptRel < neededPts; ++ptRel) {
        const uint32_t pdIdx = startPdIdx + ptRel;
        const int16_t rememberedSlot = fPdToPtSlot[pdIdx];
        const uint32_t pageOffset = ptRel * 512U;
        const uint32_t countInPt = ((pageCount - pageOffset) < 512U)
                                       ? (pageCount - pageOffset) : 512U;
        if (rememberedSlot < 0) {
            return false;
        }
        const uint32_t ptSlot = static_cast<uint32_t>(rememberedSlot);
        if (ptSlot >= fNextPtIdx || ptSlot >= kMaxPtPages ||
            fPdMappedPages[pdIdx] != countInPt ||
            pd[pdIdx] == 0ULL ||
            (pd[pdIdx] & kGgttPteAddrMask) != (fPtPhys[ptSlot] & kGgttPteAddrMask)) {
            return false;
        }
    }

    for (uint32_t ptRel = 0; ptRel < neededPts; ++ptRel) {
        const uint32_t pdIdx = startPdIdx + ptRel;
        if (fPdToPtSlot[pdIdx] >= 0) {
            const uint32_t ptSlot = static_cast<uint32_t>(fPdToPtSlot[pdIdx]);
            uint64_t *pt = reinterpret_cast<uint64_t *>(baseVa + (3U + ptSlot) * kGgttPageSize);
            memset(pt, 0, static_cast<size_t>(kGgttPageSize));
            pd[pdIdx] = 0ULL;
            fPdMappedPages[pdIdx] = 0;
        }
    }

    return fMemMgr->flushCpuCache(fTableMemId);
}

} // namespace IntelXe
