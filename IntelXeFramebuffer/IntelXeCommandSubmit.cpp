#include "IntelXeCommandSubmit.hpp"
#include "../Shared/IntelXeRcsBatchValidation.hpp"
#include "../Shared/IntelXeBcsBatchValidation.hpp"
#include "IntelXeGT.hpp"
#include "IntelXeRegisters.hpp"

#ifdef KERNEL
#include <IOKit/IOLib.h>
#include <string.h>
#else
#include <stdlib.h>
#include <string.h>
#endif

namespace IntelXe {

namespace {

inline void invalidateCacheLine(const volatile void *addr) {
#if defined(KERNEL) && defined(__x86_64__)
    __asm__ volatile("clflush (%0)" :: "r"(addr) : "memory");
    __asm__ volatile("mfence" ::: "memory");
#else
    (void)addr;
#endif
}

inline uint32_t alignUp4K(uint32_t bytes) {
    return (bytes == 0U) ? 4096U : ((bytes + 4095U) & ~4095U);
}

inline void *allocKernelZero(size_t bytes) {
#ifdef KERNEL
    void *p = IOMalloc(bytes);
    if (p) {
        bzero(p, bytes);
    }
    return p;
#else
    return calloc(1U, bytes);
#endif
}

inline void freeKernelBuf(void *p, size_t bytes) {
    if (!p) {
        return;
    }
#ifdef KERNEL
    IOFree(p, bytes);
#else
    (void)bytes;
    free(p);
#endif
}

} // namespace

void IntelXeCommandSubmit::lockSubmit() const {
#ifdef KERNEL
    if (fSubmitLock) {
        IOLockLock(fSubmitLock);
    }
#endif
}

void IntelXeCommandSubmit::unlockSubmit() const {
#ifdef KERNEL
    if (fSubmitLock) {
        IOLockUnlock(fSubmitLock);
    }
#endif
}

bool IntelXeCommandSubmit::initialize(IMmioAccessor *mmio,
                                      IGgttBackend *ggttBackend,
                                      IntelXeMemoryManager *memMgr,
                                      uint32_t ggttBaseEntry,
                                      uint32_t frontGgttOffset,
                                      uint32_t fbMemObjId,
                                      uint32_t fbPageCount,
                                      uint32_t fbStrideBytes) {
    shutdown();
    if (!mmio || !ggttBackend || !memMgr ||
        !mmio->isWritable() || !ggttBackend->isWritable() || !memMgr->isInitialized()) {
        return false;
    }
    if (ggttBaseEntry < 0x1000U || (ggttBaseEntry + kContextPages) > 0x10000U) {
        return false;
    }
    if (fbMemObjId == 0 || fbPageCount == 0 || fbStrideBytes < 64U) {
        return false;
    }

#ifdef KERNEL
    fSubmitLock = IOLockAlloc();
    if (!fSubmitLock) {
        return false;
    }
#endif

    fUserSurfaces = static_cast<UserSurfaceSlot *>(
        allocKernelZero(static_cast<size_t>(kMaxUserSurfaces) * sizeof(UserSurfaceSlot)));
    if (!fUserSurfaces) {
#ifdef KERNEL
        IOLockFree(fSubmitLock);
        fSubmitLock = nullptr;
#endif
        return false;
    }

    auto freeInitialResources = [&]() {
        freeKernelBuf(fUserSurfaces, static_cast<size_t>(kMaxUserSurfaces) * sizeof(UserSurfaceSlot));
        fUserSurfaces = nullptr;
#ifdef KERNEL
        if (fSubmitLock) {
            IOLockFree(fSubmitLock);
            fSubmitLock = nullptr;
        }
#endif
    };

    if (!fPpgtt.initialize(memMgr)) {
        freeInitialResources();
        return false;
    }
    if (!fPpgtt.mapMemoryObject(kFbPpgttVa, *memMgr, fbMemObjId, fbPageCount)) {
        fPpgtt.shutdown();
        freeInitialResources();
        return false;
    }

    // Allocate 16 MB State & Batch Arena in 1 MB scatter-gather chunks at 0x01000000
    bool arenaOk = true;
    for (uint32_t c = 0; c < kArenaChunkCount; ++c) {
        uint32_t chunkMemId = 0;
        if (!memMgr->allocate(kArenaChunkBytes, kGgttPageSize,
                              MemoryUsage::CommandBuffer,
                              MemFlags::CpuVisible | MemFlags::GpuVisible,
                              chunkMemId)) {
            arenaOk = false;
            break;
        }
        const GpuMemoryObject *chunkObj = memMgr->getObject(chunkMemId);
        if (!chunkObj || !chunkObj->cpuVirtAddr) {
            memMgr->release(chunkMemId);
            arenaOk = false;
            break;
        }
        memset(chunkObj->cpuVirtAddr, 0, kArenaChunkBytes);
        const uint64_t chunkVa = kArenaBaseVa + static_cast<uint64_t>(c) * kArenaChunkBytes;
        const uint32_t chunkPages = kArenaChunkBytes / kGgttPageSize;
        if (!fPpgtt.mapMemoryObject(chunkVa, *memMgr, chunkMemId, chunkPages,
                                    PpgttCachePolicy::Uncached) ||
            !memMgr->flushCpuCache(chunkMemId)) {
            memMgr->release(chunkMemId);
            arenaOk = false;
            break;
        }
        fArenaChunkMemIds[c] = chunkMemId;
    }
    if (!arenaOk) {
        for (uint32_t c = 0; c < kArenaChunkCount; ++c) {
            if (fArenaChunkMemIds[c] != 0) {
                const uint64_t chunkVa = kArenaBaseVa + static_cast<uint64_t>(c) * kArenaChunkBytes;
                (void)fPpgtt.unmapRange4K(chunkVa, kArenaChunkBytes / kGgttPageSize);
                memMgr->release(fArenaChunkMemIds[c]);
                fArenaChunkMemIds[c] = 0;
            }
        }
    }
    fArenaReady = arenaOk;
    fArenaCursor = 0;

    // Legacy Stage M.1: Allocate and map 64 KB 48-bit PPGTT 3D State & Instruction Heap at 48 MB
    uint32_t rcsHeapMemId = 0;
    if (memMgr->allocate(kRcsStateHeapBytes, kGgttPageSize,
                         MemoryUsage::CommandBuffer,
                         MemFlags::CpuVisible | MemFlags::GpuVisible,
                         rcsHeapMemId)) {
        const GpuMemoryObject *heapObj = memMgr->getObject(rcsHeapMemId);
        if (heapObj && heapObj->cpuVirtAddr &&
            fPpgtt.mapMemoryObject(kRcsStateHeapPpgttVa, *memMgr, rcsHeapMemId, kRcsStateHeapPages)) {
            memset(heapObj->cpuVirtAddr, 0, kRcsStateHeapBytes);
            memMgr->flushCpuCache(rcsHeapMemId);
        } else {
            memMgr->release(rcsHeapMemId);
            rcsHeapMemId = 0;
        }
    }

    auto releaseAllHeaps = [&]() {
        if (rcsHeapMemId != 0) {
            memMgr->release(rcsHeapMemId);
            rcsHeapMemId = 0;
        }
        for (uint32_t c = 0; c < kArenaChunkCount; ++c) {
            if (fArenaChunkMemIds[c] != 0) {
                memMgr->release(fArenaChunkMemIds[c]);
                fArenaChunkMemIds[c] = 0;
            }
        }
        fArenaReady = false;
    };

    uint32_t memId = 0;
    if (!memMgr->allocate(static_cast<uint64_t>(kContextPages) * kGgttPageSize, kGgttPageSize,
                          MemoryUsage::CommandBuffer,
                          MemFlags::CpuVisible | MemFlags::GpuVisible,
                          memId)) {
        releaseAllHeaps();
        fPpgtt.shutdown();
        freeInitialResources();
        return false;
    }
    const GpuMemoryObject *obj = memMgr->getObject(memId);
    if (!obj || !obj->cpuVirtAddr) {
        memMgr->release(memId);
        releaseAllHeaps();
        fPpgtt.shutdown();
        freeInitialResources();
        return false;
    }
    memset(obj->cpuVirtAddr, 0, static_cast<size_t>(obj->sizeBytes));

    auto clearGgttRange = [&](uint32_t startEntry, uint32_t count) {
        bool writesOk = true;
        for (uint32_t i = 0; i < count; ++i) {
            if (!ggttBackend->writePte(startEntry + i, 0ULL)) {
                writesOk = false;
            }
        }
        const bool flushOk = ggttBackend->flushTlb();
        return writesOk && flushOk;
    };

    // Detect uniform UEFI scratch-page PTE in upper aperture (>= 128 MB) so context
    // and back-buffer GGTT claims succeed on firmware that pre-fills unused GGTT with a scratch page.
    uint64_t scratchPte = 0ULL;
    if (ggttBaseEntry >= 0x8000U) {
        uint64_t p0 = 0ULL, p1 = 0ULL, p2 = 0ULL, p3 = 0ULL;
        if (ggttBackend->readPte(ggttBaseEntry, p0) &&
            ggttBackend->readPte(ggttBaseEntry + 1U, p1) &&
            ggttBackend->readPte(ggttBaseEntry + 2U, p2) &&
            ggttBackend->readPte(ggttBaseEntry + 3U, p3) &&
            p0 != 0ULL && p0 == p1 && p1 == p2 && p2 == p3) {
            scratchPte = p0;
        }
    }

    auto isSafeToClaimPte = [scratchPte](uint64_t pte, uint32_t entry) {
        if (pte == 0ULL) {
            return true;
        }
        if (scratchPte != 0ULL && entry >= 0x8000U && pte == scratchPte) {
            return true;
        }
        const DecodedGgttPte dec = IntelXeGGTT::decodePte(pte);
        if (!dec.valid) {
            return true;
        }
        return (entry >= 0x8000U) && dec.hasReservedSet;
    };

    for (uint32_t i = 0; i < kContextPages; ++i) {
        uint64_t existingPte = 0;
        if (!ggttBackend->readPte(ggttBaseEntry + i, existingPte) ||
            !isSafeToClaimPte(existingPte, ggttBaseEntry + i)) {
            memMgr->release(memId);
            releaseAllHeaps();
            fPpgtt.shutdown();
            freeInitialResources();
            return false;
        }
    }

    for (uint32_t i = 0; i < kContextPages; ++i) {
        const uint64_t phys = memMgr->getPagePhysAddr(memId, i);
        uint64_t pte = 0;
        if (phys == 0 ||
            !IntelXeGGTT::encodePte(phys, GgttCachePolicy::Uncached, true, pte) ||
            !ggttBackend->writePte(ggttBaseEntry + i, pte)) {
            if (!clearGgttRange(ggttBaseEntry, kContextPages)) {
                memMgr->abandonAndPinAll();
            } else {
                memMgr->release(memId);
                releaseAllHeaps();
            }
            fPpgtt.shutdown();
            freeInitialResources();
            return false;
        }
    }

    // Optional Double Buffering: allocate second framebuffer only when its
    // complete GGTT range is readable and safely claimable.
    const uint32_t backEntry = (ggttBaseEntry + kContextPages + 15U) & ~15U;
    uint32_t backMemId = 0;
    bool backMapped = false;
    if ((backEntry + fbPageCount) <= 0x10000U) {
        bool backRangeFree = true;
        uint32_t validRun = 0;
        for (uint32_t i = 0; i < fbPageCount; ++i) {
            uint64_t existingPte = 0;
            if (!ggttBackend->readPte(backEntry + i, existingPte)) {
                backRangeFree = false;
                break;
            }
            if (isSafeToClaimPte(existingPte, backEntry + i)) {
                validRun = 0;
            } else {
                ++validRun;
                if (validRun > 4U) {
                    backRangeFree = false;
                    break;
                }
            }
        }

        if (backRangeFree &&
            memMgr->allocate(static_cast<uint64_t>(fbPageCount) * kGgttPageSize, kGgttPageSize,
                             MemoryUsage::Framebuffer,
                             MemFlags::CpuVisible | MemFlags::GpuVisible,
                             backMemId)) {
            backMapped = true;
            for (uint32_t i = 0; i < fbPageCount; ++i) {
                const uint64_t phys = memMgr->getPagePhysAddr(backMemId, i);
                uint64_t pte = 0;
                if (phys == 0 ||
                    !IntelXeGGTT::encodePte(phys, GgttCachePolicy::Uncached, true, pte) ||
                    !ggttBackend->writePte(backEntry + i, pte)) {
                    backMapped = false;
                    break;
                }
            }

            if (backMapped) {
                backMapped = fPpgtt.mapMemoryObject(kBackFbPpgttVa, *memMgr, backMemId, fbPageCount);
            }
            if (!backMapped) {
                if (!clearGgttRange(backEntry, fbPageCount)) {
                    memMgr->abandonAndPinAll();
                    fPpgtt.shutdown();
                    freeInitialResources();
                    return false;
                }
                memMgr->release(backMemId);
                backMemId = 0;
            }
        }
    }

    if (!ggttBackend->flushTlb()) {
        bool cleanupOk = clearGgttRange(ggttBaseEntry, kContextPages);
        if (backMemId != 0) {
            cleanupOk = clearGgttRange(backEntry, fbPageCount) && cleanupOk;
        }
        if (!cleanupOk) {
            memMgr->abandonAndPinAll();
        } else {
            if (backMemId != 0) {
                memMgr->release(backMemId);
            }
            memMgr->release(memId);
            releaseAllHeaps();
        }
        fPpgtt.shutdown();
        freeInitialResources();
        return false;
    }

    if (backMemId != 0) {
        fBackMemId      = backMemId;
        fBackGgttEntry  = backEntry;
        fBackGgttOffset = backEntry << kGgttPageShift;
        fDoubleBuffered = true;
    }

    fMmio            = mmio;
    fGgtt            = ggttBackend;
    fMemMgr          = memMgr;
    fMemId           = memId;
    fRcsHeapMemId    = rcsHeapMemId;
    fGgttBaseEntry   = ggttBaseEntry;
    fFrontGgttOffset = frontGgttOffset;
    fFbMemObjId      = fbMemObjId;
    fFbPageCount     = fbPageCount;
    fFbStrideBytes   = fbStrideBytes;
    fSubmitSeq       = 0;
    fRcsSubmitSeq    = 0;
    fPpgttTlbDirty   = true;
    fGpuMayBeActive  = false;
    fMocsInitialized = false;
    fUseInlineRingFallback = false;
    fInitialized     = true;
    return true;
}

void IntelXeCommandSubmit::shutdown() {
    lockSubmit();
    const bool wasInitialized = fInitialized;
    fInitialized = false;
    bool cleanupOk = !fGpuMayBeActive;
    const bool hasBackMapping = fDoubleBuffered && fBackGgttEntry != 0;
    const bool hasContextMapping = wasInitialized && fGgttBaseEntry != 0;
    if (cleanupOk && wasInitialized && fPpgtt.isInitialized()) {
        cleanupOk = invalidateGpuTlbs();
    }
    if (cleanupOk && (hasBackMapping || hasContextMapping)) {
        if (!fGgtt || !fGgtt->isWritable()) {
            cleanupOk = false;
        } else {
            if (hasBackMapping) {
                for (uint32_t i = 0; i < fFbPageCount; ++i) {
                    if (!fGgtt->writePte(fBackGgttEntry + i, 0ULL)) {
                        cleanupOk = false;
                    }
                }
            }
            if (hasContextMapping) {
                for (uint32_t i = 0; i < kContextPages; ++i) {
                    if (!fGgtt->writePte(fGgttBaseEntry + i, 0ULL)) {
                        cleanupOk = false;
                    }
                }
            }
            if (!fGgtt->flushTlb()) {
                cleanupOk = false;
            }
        }
    }

    if (fMemMgr && fMemMgr->isInitialized()) {
        if (!cleanupOk) {
            fMemMgr->abandonAndPinAll();
        } else {
            for (uint32_t c = 0; c < kArenaChunkCount; ++c) {
                if (fArenaChunkMemIds[c] != 0) {
                    fMemMgr->release(fArenaChunkMemIds[c]);
                    fArenaChunkMemIds[c] = 0;
                }
            }
            if (fBackMemId != 0) {
                fMemMgr->release(fBackMemId);
            }
            if (fRcsHeapMemId != 0) {
                fMemMgr->release(fRcsHeapMemId);
            }
            if (fMemId != 0) {
                fMemMgr->release(fMemId);
            }
        }
    }
    for (uint32_t c = 0; c < kArenaChunkCount; ++c) {
        fArenaChunkMemIds[c] = 0;
    }
    fArenaReady = false;
    fArenaCursor = 0;

    if (fUserSurfaces) {
        freeKernelBuf(fUserSurfaces, static_cast<size_t>(kMaxUserSurfaces) * sizeof(UserSurfaceSlot));
        fUserSurfaces = nullptr;
    }

    fPpgtt.shutdown();
    fMmio            = nullptr;
    fGgtt            = nullptr;
    fMemMgr          = nullptr;
    fMemId           = 0;
    fRcsHeapMemId    = 0;
    fGgttBaseEntry   = 0;
    fFrontGgttOffset = 0;
    fBackMemId       = 0;
    fBackGgttEntry   = 0;
    fBackGgttOffset  = 0;
    fFbMemObjId      = 0;
    fFbPageCount     = 0;
    fFbStrideBytes   = 0;
    fSubmitSeq       = 0;
    fRcsSubmitSeq    = 0;
    fPpgttTlbDirty   = false;
    fDoubleBuffered  = false;
    fShowingBack     = false;
    fGpuMayBeActive  = false;
    fMocsInitialized = false;
    fUseInlineRingFallback = false;
    unlockSubmit();

#ifdef KERNEL
    if (fSubmitLock) {
        IOLockFree(fSubmitLock);
        fSubmitLock = nullptr;
    }
#endif
}

bool IntelXeCommandSubmit::writeArenaBytes(uint32_t arenaOffset, const void *data, uint32_t size) {
    if (!fArenaReady || !fMemMgr || !data || size == 0U ||
        arenaOffset > kArenaTotalBytes || size > (kArenaTotalBytes - arenaOffset)) {
        return false;
    }
    const uint8_t *src = static_cast<const uint8_t *>(data);
    uint32_t pos = arenaOffset;
    uint32_t rem = size;
    while (rem > 0U) {
        const uint32_t chunkIdx = pos / kArenaChunkBytes;
        const uint32_t inChunk  = pos % kArenaChunkBytes;
        const uint32_t avail    = kArenaChunkBytes - inChunk;
        const uint32_t toCopy   = (rem < avail) ? rem : avail;
        const GpuMemoryObject *chunkObj = fMemMgr->getObject(fArenaChunkMemIds[chunkIdx]);
        if (!chunkObj || !chunkObj->cpuVirtAddr) {
            return false;
        }
        memcpy(static_cast<uint8_t *>(chunkObj->cpuVirtAddr) + inChunk, src, toCopy);
        src += toCopy;
        pos += toCopy;
        rem -= toCopy;
    }
    return true;
}

bool IntelXeCommandSubmit::flushArenaRange(uint32_t arenaOffset, uint32_t size) {
    if (!fArenaReady || !fMemMgr || size == 0U ||
        arenaOffset > kArenaTotalBytes || size > (kArenaTotalBytes - arenaOffset)) {
        return false;
    }
    uint32_t pos = arenaOffset;
    uint32_t rem = size;
    while (rem > 0U) {
        const uint32_t chunkIdx = pos / kArenaChunkBytes;
        const uint32_t inChunk  = pos % kArenaChunkBytes;
        const uint32_t avail    = kArenaChunkBytes - inChunk;
        const uint32_t toFlush  = (rem < avail) ? rem : avail;
        if (!fMemMgr->flushCpuCacheRange(fArenaChunkMemIds[chunkIdx], inChunk, toFlush)) {
            return false;
        }
        pos += toFlush;
        rem -= toFlush;
    }
    return true;
}

bool IntelXeCommandSubmit::submitBlitBatch(const XeBlitRect *rects,
                                           uint32_t count,
                                           bool flipAfterSubmit,
                                           BcsSubmitResult *outResult) {
    lockSubmit();
    BcsSubmitResult localRes {};
    localRes.ppgttMapped    = fInitialized;
    localRes.doubleBuffered = fDoubleBuffered;

    if (!fInitialized || !fMmio || !fMemMgr || !fMmio->isWritable()) {
        localRes.failureReason = "ctx_not_initialized";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    if (fGpuMayBeActive) {
        localRes.failureReason = "gpu_not_idle";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    if (fPpgttTlbDirty && !invalidateGpuTlbs()) {
        localRes.failureReason = "ppgtt_tlb_invalidate_failed";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    if (count > kMaxBatchRects || (count > 0 && !rects)) {
        localRes.failureReason = "invalid_batch_count";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    const GpuMemoryObject *obj = fMemMgr->getObject(fMemId);
    if (!obj || !obj->cpuVirtAddr) {
        localRes.failureReason = "ctx_no_va";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    const bool drawToBack = (flipAfterSubmit && fDoubleBuffered) ? (!fShowingBack) : fShowingBack;
    const uint64_t targetPpgttVa    = drawToBack ? kBackFbPpgttVa : kFbPpgttVa;
    const uint32_t targetGgttOffset = drawToBack ? fBackGgttOffset : fFrontGgttOffset;

    const uint32_t hwspGgtt    = (fGgttBaseEntry + 0U) << kGgttPageShift;
    const uint32_t ringGgtt    = (fGgttBaseEntry + 1U) << kGgttPageShift;
    const uint32_t scratchGgtt = (fGgttBaseEntry + 5U) << kGgttPageShift;
    const uint32_t lrcaGgtt    = (fGgttBaseEntry + 6U) << kGgttPageShift;
    const uint64_t pml4Phys    = fPpgtt.pml4PhysAddr();

    uint8_t *baseVa = static_cast<uint8_t *>(obj->cpuVirtAddr);
    uint32_t *ring     = reinterpret_cast<uint32_t *>(baseVa + 1U * kGgttPageSize);
    volatile uint32_t *scratch = reinterpret_cast<volatile uint32_t *>(baseVa + 5U * kGgttPageSize);
    uint32_t *lrcState = reinterpret_cast<uint32_t *>(baseVa + 7U * kGgttPageSize);

    const uint32_t seq     = ++fSubmitSeq;
    const uint32_t fence0  = (seq == 1U) ? kFenceMagic0 : (0xA0000000U | seq);
    const uint32_t fence1  = (seq == 1U) ? kFenceMagic1 : (0xB0000000U | seq);

    scratch[0] = 0U;
    scratch[2] = 0U;

    uint32_t idx = 0;
    ring[idx++] = 0x10400002U;
    ring[idx++] = scratchGgtt;
    ring[idx++] = 0U;
    ring[idx++] = fence0;

    const uint32_t br13 = 0x03F00000U | (fFbStrideBytes & 0xFFFFU);
    const uint32_t fbLo = static_cast<uint32_t>(targetPpgttVa & 0xFFFFFFFFULL);
    const uint32_t fbHi = static_cast<uint32_t>(targetPpgttVa >> 32);

    for (uint32_t r = 0; r < count; ++r) {
        const XeBlitRect &rc = rects[r];
        if (rc.x2 <= rc.x1 || rc.y2 <= rc.y1 || rc.x2 > 1920U || rc.y2 > 1080U) {
            continue;
        }
        ring[idx++] = 0x54300005U;
        ring[idx++] = br13;
        ring[idx++] = (static_cast<uint32_t>(rc.y1) << 16) | static_cast<uint32_t>(rc.x1);
        ring[idx++] = (static_cast<uint32_t>(rc.y2) << 16) | static_cast<uint32_t>(rc.x2);
        ring[idx++] = fbLo;
        ring[idx++] = fbHi;
        ring[idx++] = rc.color;
    }

    if ((idx & 1U) != 0U) {
        ring[idx++] = 0x00000000U;
    }

    ring[idx++] = 0x13004002U;
    ring[idx++] = (scratchGgtt + 8U) | (1U << 2);
    ring[idx++] = 0U;
    ring[idx++] = fence1;

    if ((idx & 1U) != 0U) {
        ring[idx++] = 0x00000000U;
    }
    const uint32_t tailBytes = idx * 4U;
    localRes.tailWritten = tailBytes;

    memset(lrcState, 0, 256U);
    uint32_t c = 0;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x1100101BU;
    lrcState[c++] = 0x22244U; lrcState[c++] = 0x00090009U;
    lrcState[c++] = 0x22034U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22030U; lrcState[c++] = tailBytes;
    lrcState[c++] = 0x22038U; lrcState[c++] = ringGgtt;
    lrcState[c++] = 0x2203CU; lrcState[c++] = ((kRingPages - 1U) << 12) | 0x00000001U;
    lrcState[c++] = 0x22168U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22140U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22110U; lrcState[c++] = 0x00000010U;
    lrcState[c++] = 0x2211CU; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22114U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22118U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x221C0U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x221C4U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x221C8U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x11001013U;
    lrcState[c++] = 0x223A8U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x2228CU; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22288U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22284U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22280U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x2227CU; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22278U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22274U; lrcState[c++] = static_cast<uint32_t>(pml4Phys >> 32);
    lrcState[c++] = 0x22270U; lrcState[c++] = static_cast<uint32_t>(pml4Phys & 0xFFFFFFFFULL);
    lrcState[c++] = 0x22094U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x05000000U;

    if (!fMemMgr->flushCpuCache(fMemId)) {
        localRes.failureReason = "context_cache_flush_failed";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    if (!IntelXeGT::acquireForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9)) {
        localRes.failureReason = "forcewake_gt_failed";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    (void)fMmio->read32(Regs::kBcs0RingHead, localRes.headBefore);
    const bool setupOk = fMmio->write32(Regs::kBcs0RingHwsPga, hwspGgtt) &&
                         fMmio->write32(Regs::kBcs0RingModeGen7, Regs::kRingModeRunListSet);
    const uint32_t descLo = (lrcaGgtt & 0xFFFFF000U) | 0x00000139U;
    const uint32_t descHi = ((seq & 0x0007FFFFU) << 1) | 1U;
    const bool wLo = setupOk && fMmio->write32(Regs::kBcs0ExeclistSq0Lo, descLo);
    const bool wHi = wLo && fMmio->write32(Regs::kBcs0ExeclistSq0Hi, descHi);
    if (!wHi) {
        localRes.failureReason = "bcs_context_program_failed";
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    fGpuMayBeActive = true;
    const bool wCr = fMmio->write32(Regs::kBcs0ExeclistCtrl, 0x00000001U);
    localRes.submitted = wCr;

    for (uint32_t i = 0; i < kPollTries; ++i) {
        invalidateCacheLine(scratch);
        const uint32_t s0 = scratch[0];
        const uint32_t s2 = scratch[2];
        localRes.scratch0 = s0;
        localRes.scratch1 = s2;
        if (s0 == fence0 && s2 == fence1) {
            localRes.fenceOk = true;
            break;
        }
#ifdef KERNEL
        IODelay(50);
#endif
    }

    (void)fMmio->read32(Regs::kBcs0RingHead, localRes.headAfter);
    (void)fMmio->read32(Regs::kBcs0RingActhd, localRes.bcsActhd);
    (void)fMmio->read32(Regs::kBcs0RingCtl, localRes.bcsCtlAfter);
    (void)fMmio->read32(Regs::kBcs0RingMiMode, localRes.bcsMiModeAfter);
    (void)fMmio->read32(Regs::kBcs0RingModeGen7, localRes.ringModeAfter);
    (void)fMmio->read32(Regs::kBcs0ExeclistStatusLo, localRes.execlistStatLo);
    (void)fMmio->read32(Regs::kBcs0ExeclistStatusHi, localRes.execlistStatHi);
    localRes.headAdvanced = ((localRes.headAfter & 0x001FFFFCU) == tailBytes);

    if (!localRes.fenceOk) {
        resetBcsEngineOnTimeout(localRes);
    }

    (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);

    bool flipConfirmed = !(flipAfterSubmit && fDoubleBuffered);
    if (localRes.fenceOk && flipAfterSubmit && fDoubleBuffered) {
        const uint32_t flipReg = targetGgttOffset & Regs::kPlaneSurfAddrMask;
        if (fMmio->write32(Regs::kPlaneSurfA, flipReg)) {
            for (uint32_t p = 0; p < 125U; ++p) {
                uint32_t live = 0;
                if (fMmio->read32(Regs::kPlaneSurfLiveA, live) &&
                    ((live & Regs::kPlaneSurfAddrMask) == flipReg)) {
                    flipConfirmed = true;
                    break;
                }
#ifdef KERNEL
                IODelay(200);
#endif
            }
        }
        if (flipConfirmed) {
            fShowingBack = drawToBack;
        }
    }

    if (localRes.fenceOk) {
        fGpuMayBeActive = !flipConfirmed;
        if (!flipConfirmed) {
            localRes.failureReason = "page_flip_timeout";
        }
    } else if (!localRes.failureReason) {
        localRes.failureReason = localRes.headAdvanced ? "head_ok_fence_mismatch" : "execlist_timeout";
    }
    if (outResult) {
        *outResult = localRes;
    }
    unlockSubmit();
    return localRes.fenceOk && flipConfirmed;
}

bool IntelXeCommandSubmit::executeBcsBatchBuffer(uint64_t batchGpuVa, BcsSubmitResult *outResult) {
    BcsSubmitResult localRes {};
    localRes.ppgttMapped = fInitialized;
    localRes.doubleBuffered = fDoubleBuffered;

    const GpuMemoryObject *obj = fMemMgr->getObject(fMemId);
    if (!obj || !obj->cpuVirtAddr) {
        localRes.failureReason = "ctx_no_va";
        if (outResult) { *outResult = localRes; }
        return false;
    }

    const uint32_t hwspGgtt    = (fGgttBaseEntry + 0U) << kGgttPageShift;
    const uint32_t ringGgtt    = (fGgttBaseEntry + 1U) << kGgttPageShift;
    const uint32_t scratchGgtt = (fGgttBaseEntry + 5U) << kGgttPageShift;
    const uint32_t lrcaGgtt    = (fGgttBaseEntry + 6U) << kGgttPageShift;
    const uint64_t pml4Phys    = fPpgtt.pml4PhysAddr();

    uint8_t *baseVa = static_cast<uint8_t *>(obj->cpuVirtAddr);
    uint32_t *ring     = reinterpret_cast<uint32_t *>(baseVa + 1U * kGgttPageSize);
    volatile uint32_t *scratch = reinterpret_cast<volatile uint32_t *>(baseVa + 5U * kGgttPageSize);
    uint32_t *lrcState = reinterpret_cast<uint32_t *>(baseVa + 7U * kGgttPageSize);

    const uint32_t seq    = ++fSubmitSeq;
    const uint32_t fence0 = 0xBC000000U | (seq & 0x00FFFFFFU);
    const uint32_t fence1 = 0xBD000000U | (seq & 0x00FFFFFFU);

    scratch[0] = 0U;
    scratch[2] = 0U;

    uint32_t idx = 0;
    ring[idx++] = 0x18800101U; // MI_BATCH_BUFFER_START (PPGTT = bit 8 = 1)
    ring[idx++] = static_cast<uint32_t>(batchGpuVa & 0xFFFFFFFFULL);
    ring[idx++] = static_cast<uint32_t>(batchGpuVa >> 32U);
    ring[idx++] = 0x00000000U;

    ring[idx++] = 0x10400002U; // MI_STORE_DATA_IMM -> scratch[0]
    ring[idx++] = scratchGgtt;
    ring[idx++] = 0U;
    ring[idx++] = fence0;

    ring[idx++] = 0x13004002U; // MI_FLUSH_DW -> scratch[2]
    ring[idx++] = (scratchGgtt + 8U) | (1U << 2);
    ring[idx++] = 0U;
    ring[idx++] = fence1;

    if ((idx & 1U) != 0U) {
        ring[idx++] = 0x00000000U;
    }
    const uint32_t tailBytes = idx * 4U;
    localRes.tailWritten = tailBytes;

    memset(lrcState, 0, 256U);
    uint32_t c = 0;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x1100101BU;
    lrcState[c++] = 0x22244U; lrcState[c++] = 0x00090009U;
    lrcState[c++] = 0x22034U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22030U; lrcState[c++] = tailBytes;
    lrcState[c++] = 0x22038U; lrcState[c++] = ringGgtt;
    lrcState[c++] = 0x2203CU; lrcState[c++] = ((kRingPages - 1U) << 12) | 0x00000001U;
    lrcState[c++] = 0x22168U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22140U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22110U; lrcState[c++] = 0x00000010U;
    lrcState[c++] = 0x2211CU; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22114U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22118U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x221C0U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x221C4U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x221C8U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x11001013U;
    lrcState[c++] = 0x223A8U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x2228CU; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22288U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22284U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22280U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x2227CU; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22278U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x22274U; lrcState[c++] = static_cast<uint32_t>(pml4Phys >> 32);
    lrcState[c++] = 0x22270U; lrcState[c++] = static_cast<uint32_t>(pml4Phys & 0xFFFFFFFFULL);
    lrcState[c++] = 0x22094U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x05000000U;

    if (!fMemMgr->flushCpuCache(fMemId)) {
        localRes.failureReason = "context_cache_flush_failed";
        if (outResult) { *outResult = localRes; }
        return false;
    }

    if (!IntelXeGT::acquireForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9)) {
        localRes.failureReason = "forcewake_gt_failed";
        if (outResult) { *outResult = localRes; }
        return false;
    }

    (void)fMmio->read32(Regs::kBcs0RingHead, localRes.headBefore);
    const bool setupOk = fMmio->write32(Regs::kBcs0RingHwsPga, hwspGgtt) &&
                         fMmio->write32(Regs::kBcs0RingModeGen7, Regs::kRingModeRunListSet);
    const uint32_t descLo = (lrcaGgtt & 0xFFFFF000U) | 0x00000139U;
    const uint32_t descHi = ((seq & 0x0007FFFFU) << 1) | 1U;
    const bool wLo = setupOk && fMmio->write32(Regs::kBcs0ExeclistSq0Lo, descLo);
    const bool wHi = wLo && fMmio->write32(Regs::kBcs0ExeclistSq0Hi, descHi);
    if (!wHi) {
        localRes.failureReason = "bcs_context_program_failed";
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
        if (outResult) { *outResult = localRes; }
        return false;
    }

    fGpuMayBeActive = true;
    localRes.submitted = fMmio->write32(Regs::kBcs0ExeclistCtrl, 0x00000001U);

    for (uint32_t i = 0; i < kPollTries; ++i) {
        invalidateCacheLine(scratch);
        const uint32_t s0 = scratch[0];
        const uint32_t s2 = scratch[2];
        localRes.scratch0 = s0;
        localRes.scratch1 = s2;
        if (s0 == fence0 && s2 == fence1) {
            localRes.fenceOk = true;
            break;
        }
#ifdef KERNEL
        IODelay(50);
#endif
    }

    (void)fMmio->read32(Regs::kBcs0RingHead, localRes.headAfter);
    (void)fMmio->read32(Regs::kBcs0RingActhd, localRes.bcsActhd);
    localRes.headAdvanced = ((localRes.headAfter & 0x001FFFFCU) == tailBytes);

    if (localRes.fenceOk) {
        fGpuMayBeActive = false;
    } else {
        resetBcsEngineOnTimeout(localRes);
    }

    (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
    if (outResult) { *outResult = localRes; }
    return localRes.fenceOk;
}

bool IntelXeCommandSubmit::submitBcsCommandBatch(const uint32_t *dwords, uint32_t dwordCount,
                                                 BcsSubmitResult *outResult) {
    lockSubmit();
    BcsSubmitResult localRes {};
    if (!fInitialized || !fArenaReady || !fMmio || !fMemMgr || !fMmio->isWritable()) {
        localRes.failureReason = "ctx_not_initialized";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    if (fGpuMayBeActive) {
        localRes.failureReason = "gpu_not_idle";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    if (fPpgttTlbDirty && !invalidateGpuTlbs()) {
        localRes.failureReason = "ppgtt_tlb_invalidate_failed";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    uint32_t payloadDwords = 0U;
    if (!getBcsBatchPayloadDwordCount(dwords, dwordCount, payloadDwords) ||
        !validateBcsBatchCommands(dwords, payloadDwords)) {
        localRes.failureReason = "invalid_bcs_batch";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    const uint32_t payloadBytes = payloadDwords * static_cast<uint32_t>(sizeof(uint32_t));
    const uint32_t endDwords[2] = { kBcsMiBatchBufferEnd, kBcsMiNoop };
    const uint32_t sliceBytes = alignUp4K(payloadBytes + sizeof(endDwords));
    if (sliceBytes > kArenaTotalBytes) {
        localRes.failureReason = "bcs_batch_too_large";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    if (fArenaCursor > (kArenaTotalBytes - sliceBytes)) {
        fArenaCursor = 0U;
    }
    const uint32_t slotOff = fArenaCursor;
    fArenaCursor += sliceBytes;

    const bool ok = writeArenaBytes(slotOff, dwords, payloadBytes) &&
                    writeArenaBytes(slotOff + payloadBytes, endDwords, sizeof(endDwords)) &&
                    flushArenaRange(slotOff, sliceBytes) &&
                    executeBcsBatchBuffer(kArenaBaseVa + slotOff, &localRes);
    if (outResult) { *outResult = localRes; }
    unlockSubmit();
    return ok;
}

bool IntelXeCommandSubmit::initializeRcsMocs() {
    if (fMocsInitialized) return true;
    if (!fMmio || !fMmio->isWritable()) return false;

    const bool mocs0   = fMmio->write32(Regs::kGen12GlobalMocs0, Regs::kGen12MocsPteControl);
    const bool mocs1   = fMmio->write32(Regs::kGen12GlobalMocs1, Regs::kGen12MocsPteControl);
    const bool mocs2   = fMmio->write32(Regs::kGen12GlobalMocs2, Regs::kGen12MocsWbLlcControl);
    const bool mocs3   = fMmio->write32(Regs::kGen12GlobalMocs3, Regs::kGen12MocsWbLlcControl);
    const bool l3cc0   = fMmio->write32(Regs::kGen9LncfcMocs0, Regs::kGen12MocsPteL3ccPair);
    const bool l3cc1   = fMmio->write32(Regs::kGen9LncfcMocs1, Regs::kGen12MocsWbL3ccPair);
    const bool l3alloc = fMmio->write32(Regs::kGen12L3Alloc, (88U << 25) | (32U << 1));
    const bool ffMode2 = fMmio->write32(Regs::kGen12FfMode2, 0xE004E000U);
    const bool csDbg2  = fMmio->write32(Regs::kGen12CsDebugMode2, 0x00020002U);
    fMocsInitialized = mocs0 && mocs1 && mocs2 && mocs3 && l3cc0 && l3cc1 &&
                       l3alloc && ffMode2 && csDbg2;
    return fMocsInitialized;
}

bool IntelXeCommandSubmit::invalidateGpuTlbs() {
    if (!fMmio || !fMmio->isWritable()) {
        return false;
    }

    const bool fwGt = IntelXeGT::acquireForcewake(*fMmio, Regs::kForcewakeGtGen9,
                                                   Regs::kForcewakeAckGtGen9);
    if (!fwGt) {
        return false;
    }
    const bool fwRn = IntelXeGT::acquireForcewake(*fMmio, Regs::kForcewakeRenderGen9,
                                                   Regs::kForcewakeAckRenderGen9);
    if (!fwRn) {
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9,
                                          Regs::kForcewakeAckGtGen9);
        return false;
    }

    bool ok = fMmio->write32(Regs::kGen12GfxTlbInvCr, Regs::kGen12EngineTlbInvBit) &&
              fMmio->write32(Regs::kGen12BltTlbInvCr, Regs::kGen12EngineTlbInvBit);
    if (ok) {
        bool rcsDone = false;
        bool bltDone = false;
        for (uint32_t i = 0; i < 400U; ++i) {
            uint32_t rcs = 0;
            uint32_t blt = 0;
            if (!fMmio->read32(Regs::kGen12GfxTlbInvCr, rcs) ||
                !fMmio->read32(Regs::kGen12BltTlbInvCr, blt)) {
                ok = false;
                break;
            }
            rcsDone = ((rcs & Regs::kGen12EngineTlbInvBit) == 0U);
            bltDone = ((blt & Regs::kGen12EngineTlbInvBit) == 0U);
            if (rcsDone && bltDone) {
                break;
            }
#ifdef KERNEL
            IODelay(10);
#endif
        }
        ok = ok && rcsDone && bltDone;
    }

    const bool releaseRn = IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9,
                                                        Regs::kForcewakeAckRenderGen9);
    const bool releaseGt = IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9,
                                                        Regs::kForcewakeAckGtGen9);
    ok = ok && releaseRn && releaseGt;
    if (ok) {
        fPpgttTlbDirty = false;
    }
    return ok;
}

void IntelXeCommandSubmit::resetRcsEngineOnTimeout(RcsSubmitResult &res, uint32_t tailBytes) {
    uint32_t acthd = 0, instdone = 0;
    (void)fMmio->read32(Regs::kRcs0RingActhd, acthd);
    (void)fMmio->read32(Regs::kRcs0RingInstdone, instdone);
#ifdef KERNEL
    IOLog("[IntelXeRCS] timeout: head=0x%x tail=0x%x acthd=0x%x instdone=0x%x s0=0x%x s2=0x%x -> resetting RCS0 (GDRST)\n",
          res.headAfter, tailBytes, acthd, instdone, res.scratch0, res.scratch1);
#else
    (void)tailBytes;
#endif
    bool ringResetDone = false;
    bool renderResetDone = false;
    bool resetOk = fMmio->write32(Regs::kRcs0RingResetCtl, 0x00010001U);
    if (resetOk) {
        for (uint32_t r = 0; r < 200U; ++r) {
            uint32_t rctl = 0;
            if (!fMmio->read32(Regs::kRcs0RingResetCtl, rctl)) {
                resetOk = false;
                break;
            }
            if ((rctl & 0x00000002U) != 0U) {
                ringResetDone = true;
                break;
            }
#ifdef KERNEL
            IODelay(50);
#endif
        }
    }
    resetOk = resetOk && ringResetDone;
    if (resetOk && fMmio->write32(Regs::kGen6Gdrst, 0x00000002U)) { // GRDOM_RENDER
        for (uint32_t r = 0; r < 200U; ++r) {
            uint32_t gdrst = 0;
            if (!fMmio->read32(Regs::kGen6Gdrst, gdrst)) {
                resetOk = false;
                break;
            }
            if ((gdrst & 0x00000002U) == 0U) {
                renderResetDone = true;
                break;
            }
#ifdef KERNEL
            IODelay(50);
#endif
        }
    } else {
        resetOk = false;
    }
    resetOk = resetOk && renderResetDone;
    if (!fMmio->write32(Regs::kRcs0RingResetCtl, 0x00010000U)) {
        resetOk = false;
    }
    fGpuMayBeActive = !resetOk;
    res.failureReason = resetOk
        ? (res.headAdvanced ? "rcs_head_ok_fence_mismatch" : "rcs_execlist_timeout")
        : "rcs_reset_unconfirmed";
}

void IntelXeCommandSubmit::resetBcsEngineOnTimeout(BcsSubmitResult &res) {
    bool ringResetDone = false;
    bool bltResetDone  = false;
    bool resetOk = fMmio->write32(Regs::kBcs0RingResetCtl, 0x00010001U);
    if (resetOk) {
        for (uint32_t r = 0; r < 200U; ++r) {
            uint32_t rctl = 0;
            if (!fMmio->read32(Regs::kBcs0RingResetCtl, rctl)) {
                resetOk = false;
                break;
            }
            if ((rctl & 0x00000002U) != 0U) {
                ringResetDone = true;
                break;
            }
#ifdef KERNEL
            IODelay(50);
#endif
        }
    }
    resetOk = resetOk && ringResetDone;
    if (resetOk && fMmio->write32(Regs::kGen6Gdrst, 0x00000004U)) { // GRDOM_BLT
        for (uint32_t r = 0; r < 200U; ++r) {
            uint32_t gdrst = 0;
            if (!fMmio->read32(Regs::kGen6Gdrst, gdrst)) {
                resetOk = false;
                break;
            }
            if ((gdrst & 0x00000004U) == 0U) {
                bltResetDone = true;
                break;
            }
#ifdef KERNEL
            IODelay(50);
#endif
        }
    } else {
        resetOk = false;
    }
    resetOk = resetOk && bltResetDone;
    if (!fMmio->write32(Regs::kBcs0RingResetCtl, 0x00010000U)) {
        resetOk = false;
    }
    fGpuMayBeActive = !resetOk;
    if (!resetOk) {
        res.failureReason = "bcs_reset_unconfirmed";
    }
}

bool IntelXeCommandSubmit::runRcsSmokeTest(RcsSubmitResult &outResult) {
    lockSubmit();
    outResult = {};
    if (!fInitialized || !fMmio || !fMemMgr || !fMmio->isWritable()) {
        outResult.failureReason = "ctx_not_initialized";
        unlockSubmit();
        return false;
    }
    if (fGpuMayBeActive) {
        outResult.failureReason = "gpu_not_idle";
        unlockSubmit();
        return false;
    }
    if (fPpgttTlbDirty && !invalidateGpuTlbs()) {
        outResult.failureReason = "ppgtt_tlb_invalidate_failed";
        unlockSubmit();
        return false;
    }
    const GpuMemoryObject *obj = fMemMgr->getObject(fMemId);
    if (!obj || !obj->cpuVirtAddr) {
        outResult.failureReason = "ctx_no_va";
        unlockSubmit();
        return false;
    }

    const uint32_t hwspGgtt    = (fGgttBaseEntry + 0U) << kGgttPageShift;
    const uint32_t ringGgtt    = (fGgttBaseEntry + 1U) << kGgttPageShift;
    const uint32_t scratchGgtt = (fGgttBaseEntry + 5U) << kGgttPageShift;
    const uint32_t lrcaGgtt    = (fGgttBaseEntry + 8U) << kGgttPageShift;
    const uint64_t pml4Phys    = fPpgtt.pml4PhysAddr();

    uint8_t *baseVa = static_cast<uint8_t *>(obj->cpuVirtAddr);
    uint32_t *ring     = reinterpret_cast<uint32_t *>(baseVa + 1U * kGgttPageSize);
    volatile uint32_t *scratch = reinterpret_cast<volatile uint32_t *>(baseVa + 5U * kGgttPageSize);
    uint32_t *lrcState = reinterpret_cast<uint32_t *>(baseVa + 9U * kGgttPageSize);

    scratch[0] = 0U;
    scratch[2] = 0U;

    uint32_t idx = 0;
    ring[idx++] = 0x10400002U;
    ring[idx++] = scratchGgtt;
    ring[idx++] = 0U;
    ring[idx++] = kRcsMagic0;

    ring[idx++] = 0x7A000004U;
    ring[idx++] = 0x01104000U;
    ring[idx++] = scratchGgtt + 8U;
    ring[idx++] = 0U;
    ring[idx++] = kRcsMagic1;
    ring[idx++] = 0U;

    if ((idx & 1U) != 0U) {
        ring[idx++] = 0x00000000U;
    }
    const uint32_t tailBytes = idx * 4U;
    outResult.tailWritten = tailBytes;

    memset(lrcState, 0, 256U);
    uint32_t c = 0;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x1100101BU;
    lrcState[c++] = 0x02244U; lrcState[c++] = 0x00090009U;
    lrcState[c++] = 0x02034U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02030U; lrcState[c++] = tailBytes;
    lrcState[c++] = 0x02038U; lrcState[c++] = ringGgtt;
    lrcState[c++] = 0x0203CU; lrcState[c++] = ((kRingPages - 1U) << 12) | 0x00000001U;
    lrcState[c++] = 0x02168U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02140U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02110U; lrcState[c++] = 0x00000010U;
    lrcState[c++] = 0x0211CU; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02114U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02118U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x021C0U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x021C4U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x021C8U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x11001013U;
    lrcState[c++] = 0x023A8U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x0228CU; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02288U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02284U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02280U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x0227CU; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02278U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02274U; lrcState[c++] = static_cast<uint32_t>(pml4Phys >> 32);
    lrcState[c++] = 0x02270U; lrcState[c++] = static_cast<uint32_t>(pml4Phys & 0xFFFFFFFFULL);
    lrcState[c++] = 0x02094U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x05000000U;

    if (!fMemMgr->flushCpuCache(fMemId)) {
        outResult.failureReason = "context_cache_flush_failed";
        unlockSubmit();
        return false;
    }

    const bool fwGt = IntelXeGT::acquireForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
    const bool fwRn = IntelXeGT::acquireForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
    if (!fwGt || !fwRn) {
        if (fwRn) { IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9); }
        if (fwGt) { IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9); }
        outResult.failureReason = "forcewake_render_failed";
        unlockSubmit();
        return false;
    }
    if (!initializeRcsMocs()) {
        outResult.failureReason = "rcs_mocs_init_failed";
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
        unlockSubmit();
        return false;
    }

    const bool setupOk = fMmio->write32(Regs::kRcs0RingHwsPga, hwspGgtt) &&
                         fMmio->write32(Regs::kRcs0RingModeGen7, Regs::kRingModeRunListSet);
    const uint32_t descLo = (lrcaGgtt & 0xFFFFF000U) | 0x00000139U;
    const uint32_t descHi = 0x00000002U;
    const bool wLo = setupOk && fMmio->write32(Regs::kRcs0ExeclistSq0Lo, descLo);
    const bool wHi = wLo && fMmio->write32(Regs::kRcs0ExeclistSq0Hi, descHi);
    if (!wHi) {
        outResult.failureReason = "rcs_context_program_failed";
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
        unlockSubmit();
        return false;
    }
    fGpuMayBeActive = true;
    const bool wCr = fMmio->write32(Regs::kRcs0ExeclistCtrl, 0x00000001U);
    outResult.submitted = wCr;

    for (uint32_t i = 0; i < kPollTries; ++i) {
        invalidateCacheLine(scratch);
        const uint32_t s0 = scratch[0];
        const uint32_t s2 = scratch[2];
        outResult.scratch0 = s0;
        outResult.scratch1 = s2;
        if (s0 == kRcsMagic0 && s2 == kRcsMagic1) {
            outResult.fenceOk = true;
            break;
        }
#ifdef KERNEL
        IODelay(100);
#endif
    }

    (void)fMmio->read32(Regs::kRcs0RingHead, outResult.headAfter);
    (void)fMmio->read32(Regs::kRcs0RingModeGen7, outResult.ringModeAfter);
    (void)fMmio->read32(Regs::kRcs0ExeclistStatusLo, outResult.execlistStatLo);
    (void)fMmio->read32(Regs::kRcs0ExeclistStatusHi, outResult.execlistStatHi);
    outResult.headAdvanced = ((outResult.headAfter & 0x001FFFFCU) == tailBytes);

    if (outResult.fenceOk) {
        fGpuMayBeActive = false;
    } else {
        resetRcsEngineOnTimeout(outResult, tailBytes);
    }

    (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
    (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);

    unlockSubmit();
    return outResult.fenceOk;
}

bool IntelXeCommandSubmit::executeRcsBatchBuffer(uint64_t batchGpuVa,
                                                 const uint32_t *inlineFallbackDwords,
                                                 uint32_t inlineFallbackDwordCount,
                                                 RcsSubmitResult *outResult) {
    RcsSubmitResult localRes {};
    const GpuMemoryObject *obj = fMemMgr->getObject(fMemId);
    if (!obj || !obj->cpuVirtAddr) {
        localRes.failureReason = "ctx_no_va";
        if (outResult) { *outResult = localRes; }
        return false;
    }

    const uint32_t hwspGgtt    = (fGgttBaseEntry + 0U) << kGgttPageShift;
    const uint32_t ringGgtt    = (fGgttBaseEntry + 1U) << kGgttPageShift;
    const uint32_t scratchGgtt = (fGgttBaseEntry + 5U) << kGgttPageShift;
    const uint32_t bbGgtt      = (fGgttBaseEntry + 6U) << kGgttPageShift;
    const uint32_t lrcaGgtt    = (fGgttBaseEntry + 8U) << kGgttPageShift;
    const uint64_t pml4Phys    = fPpgtt.pml4PhysAddr();

    uint8_t *baseVa = static_cast<uint8_t *>(obj->cpuVirtAddr);
    uint32_t *ring     = reinterpret_cast<uint32_t *>(baseVa + 1U * kGgttPageSize);
    volatile uint32_t *scratch = reinterpret_cast<volatile uint32_t *>(baseVa + 5U * kGgttPageSize);
    uint32_t *bb       = reinterpret_cast<uint32_t *>(baseVa + 6U * kGgttPageSize);
    uint32_t *lrcState = reinterpret_cast<uint32_t *>(baseVa + 9U * kGgttPageSize);

    const uint32_t seq    = fRcsSubmitSeq + 1U;
    const uint32_t fence0 = 0x3D000000U | (seq & 0x00FFFFFFU);
    const uint32_t fence1 = 0x3DF00000U | (seq & 0x000FFFFFU);
    scratch[0] = 0U;
    scratch[2] = 0U;
    scratch[4] = 0xDEADBEEFU;

    uint32_t idx = 0;
    ring[idx++] = 0x00800000U; // MI_SET_PREDICATE (OFF)

    const bool canUseInlineFallback =
        (inlineFallbackDwords != nullptr) && (inlineFallbackDwordCount > 0U) &&
        (inlineFallbackDwordCount <= 2040U);

    if (!fUseInlineRingFallback && batchGpuVa != 0ULL) {
        // Primary: MI_BATCH_BUFFER_START in 48-bit PPGTT (bit 8 = 1)
        ring[idx++] = 0x18800101U;
        ring[idx++] = static_cast<uint32_t>(batchGpuVa & 0xFFFFFFFFULL);
        ring[idx++] = static_cast<uint32_t>(batchGpuVa >> 32U);
    } else if (canUseInlineFallback) {
        for (uint32_t i = 0; i < inlineFallbackDwordCount; ++i) {
            bb[i] = inlineFallbackDwords[i];
        }
        bb[inlineFallbackDwordCount] = 0x05000000U;
        ring[idx++] = 0x18800001U; // GGTT fallback (bit 8 = 0)
        ring[idx++] = bbGgtt;
        ring[idx++] = 0U;
    } else {
        localRes.failureReason = "no_valid_batch_target";
        if (outResult) { *outResult = localRes; }
        return false;
    }

    ring[idx++] = 0x12400002U; // MI_STORE_REGISTER_MEM (IA_VERTICES_COUNT -> scratch[4])
    ring[idx++] = 0x00002300U;
    ring[idx++] = scratchGgtt + 16U;
    ring[idx++] = 0U;

    ring[idx++] = 0x10400002U; // MI_STORE_DATA_IMM -> scratch[0] = fence0
    ring[idx++] = scratchGgtt;
    ring[idx++] = 0U;
    ring[idx++] = fence0;

    ring[idx++] = 0x7A000004U; // Gen12 PIPE_CONTROL -> scratch[2] = fence1
    ring[idx++] = 0x01105000U;
    ring[idx++] = scratchGgtt + 8U;
    ring[idx++] = 0U;
    ring[idx++] = fence1;
    ring[idx++] = 0U;

    if ((idx & 1U) != 0U) {
        ring[idx++] = 0x00000000U;
    }
    const uint32_t tailBytes = idx * static_cast<uint32_t>(sizeof(uint32_t));
    localRes.tailWritten = tailBytes;

    memset(lrcState, 0, 256U);
    uint32_t c = 0;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x1100101BU;
    lrcState[c++] = 0x02244U; lrcState[c++] = 0x00090009U;
    lrcState[c++] = 0x02034U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02030U; lrcState[c++] = tailBytes;
    lrcState[c++] = 0x02038U; lrcState[c++] = ringGgtt;
    lrcState[c++] = 0x0203CU; lrcState[c++] = ((kRingPages - 1U) << 12) | 0x00000001U;
    lrcState[c++] = 0x02168U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02140U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02110U; lrcState[c++] = 0x00000010U;
    lrcState[c++] = 0x0211CU; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02114U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02118U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x021C0U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x021C4U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x021C8U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x11001013U;
    lrcState[c++] = 0x023A8U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x0228CU; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02288U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02284U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02280U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x0227CU; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02278U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x02274U; lrcState[c++] = static_cast<uint32_t>(pml4Phys >> 32);
    lrcState[c++] = 0x02270U; lrcState[c++] = static_cast<uint32_t>(pml4Phys & 0xFFFFFFFFULL);
    lrcState[c++] = 0x02094U; lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x05000000U;

    if (!fMemMgr->flushCpuCache(fMemId)) {
        localRes.failureReason = "context_cache_flush_failed";
        if (outResult) { *outResult = localRes; }
        return false;
    }

    const bool fwGt = IntelXeGT::acquireForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
    const bool fwRn = IntelXeGT::acquireForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
    if (!fwGt || !fwRn) {
        if (fwRn) { IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9); }
        if (fwGt) { IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9); }
        localRes.failureReason = "forcewake_render_failed";
        if (outResult) { *outResult = localRes; }
        return false;
    }
    if (!initializeRcsMocs()) {
        localRes.failureReason = "rcs_mocs_init_failed";
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
        if (outResult) { *outResult = localRes; }
        return false;
    }

    uint32_t tsStart = 0U;
    (void)fMmio->read32(Regs::kRcs0RingTimestamp, tsStart);

    const bool setupOk = fMmio->write32(Regs::kRcs0RingHwsPga, hwspGgtt) &&
                         fMmio->write32(Regs::kRcs0RingModeGen7, Regs::kRingModeRunListSet);
    const uint32_t descLo = (lrcaGgtt & 0xFFFFF000U) | 0x00000139U;
    const uint32_t descHi = ((seq & 0x0007FFFFU) << 1) | 2U;
    const bool wLo = setupOk && fMmio->write32(Regs::kRcs0ExeclistSq0Lo, descLo);
    const bool wHi = wLo && fMmio->write32(Regs::kRcs0ExeclistSq0Hi, descHi);
    if (!wHi) {
        localRes.failureReason = "rcs_context_program_failed";
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
        if (outResult) { *outResult = localRes; }
        return false;
    }

    fGpuMayBeActive = true;
    localRes.submitted = fMmio->write32(Regs::kRcs0ExeclistCtrl, 0x00000001U);

    for (uint32_t i = 0; i < kPollTries; ++i) {
        invalidateCacheLine(scratch);
        const uint32_t s0 = scratch[0];
        const uint32_t s2 = scratch[2];
        localRes.scratch0 = s0;
        localRes.scratch1 = s2;
        if (s0 == fence0 && s2 == fence1) {
            localRes.fenceOk = true;
            break;
        }
#ifdef KERNEL
        IODelay(50);
#endif
    }

    uint32_t tsEnd = tsStart;
    (void)fMmio->read32(Regs::kRcs0RingTimestamp, tsEnd);
    localRes.gpuStartNs = static_cast<uint64_t>(tsStart) * 52ULL;
    localRes.gpuEndNs   = static_cast<uint64_t>(tsEnd) * 52ULL;

    (void)fMmio->read32(Regs::kRcs0RingHead, localRes.headAfter);
    localRes.headAdvanced = ((localRes.headAfter & 0x001FFFFCU) == tailBytes);

    if (localRes.fenceOk) {
        fRcsSubmitSeq = seq;
        fGpuMayBeActive = false;
    } else {
        resetRcsEngineOnTimeout(localRes, tailBytes);
    }

    (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
    (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);

    if (outResult) { *outResult = localRes; }
    return localRes.fenceOk;
}

bool IntelXeCommandSubmit::submitRcsBatch(const uint32_t *dwords, uint32_t dwordCount,
                                          RcsSubmitResult *outResult) {
    lockSubmit();
    RcsSubmitResult localRes {};
    if (!fInitialized || !fMmio || !fMemMgr || !fMmio->isWritable()) {
        localRes.failureReason = "ctx_not_initialized";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    if (fGpuMayBeActive) {
        localRes.failureReason = "gpu_not_idle";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    if (fPpgttTlbDirty && !invalidateGpuTlbs()) {
        localRes.failureReason = "ppgtt_tlb_invalidate_failed";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    uint32_t payloadDwordCount = 0U;
    if (!getRcsBatchPayloadDwordCount(dwords, dwordCount, payloadDwordCount) ||
        !validateRcsBatchCommands(dwords, payloadDwordCount)) {
        localRes.failureReason = "invalid_rcs_batch";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    uint64_t batchVa = 0ULL;
    if (fArenaReady) {
        const uint32_t payloadBytes = payloadDwordCount * static_cast<uint32_t>(sizeof(uint32_t));
        const uint32_t endDwords[2] = { kRcsMiBatchBufferEnd, kRcsMiNoop };
        const uint32_t sliceBytes = alignUp4K(payloadBytes + sizeof(endDwords));
        if (sliceBytes <= kArenaTotalBytes) {
            if (fArenaCursor > (kArenaTotalBytes - sliceBytes)) {
                fArenaCursor = 0U;
            }
            const uint32_t slotOff = fArenaCursor;
            fArenaCursor += sliceBytes;
            if (writeArenaBytes(slotOff, dwords, payloadBytes) &&
                writeArenaBytes(slotOff + payloadBytes, endDwords, sizeof(endDwords)) &&
                flushArenaRange(slotOff, sliceBytes)) {
                batchVa = kArenaBaseVa + slotOff;
            }
        }
    }

    bool ok = executeRcsBatchBuffer(batchVa, dwords, payloadDwordCount, &localRes);
    if (!ok && !fUseInlineRingFallback && !fGpuMayBeActive && payloadDwordCount <= 2040U) {
        // Fallback to GGTT inline batch buffer if PPGTT MI_BATCH_BUFFER_START was rejected.
        fUseInlineRingFallback = true;
        ok = executeRcsBatchBuffer(0ULL, dwords, payloadDwordCount, &localRes);
    }
    if (outResult) { *outResult = localRes; }
    unlockSubmit();
    return ok;
}

bool IntelXeCommandSubmit::submitRcsTransaction(const RcsTransactionInput &tx,
                                                RcsSubmitResult *outResult) {
    lockSubmit();
    RcsSubmitResult localRes {};
    if (!fInitialized || !fArenaReady || !fMmio || !fMemMgr || !fMmio->isWritable()) {
        localRes.failureReason = "ctx_or_arena_not_initialized";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    if (fGpuMayBeActive) {
        localRes.failureReason = "gpu_not_idle";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    if (fPpgttTlbDirty && !invalidateGpuTlbs()) {
        localRes.failureReason = "ppgtt_tlb_invalidate_failed";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    if (!tx.commands || tx.commandDwords == 0U ||
        tx.surfaceSize > kMaxSectionBytes || tx.dynamicSize > kMaxSectionBytes ||
        tx.instructionSize > kMaxSectionBytes || tx.generalSize > kMaxSectionBytes) {
        localRes.failureReason = "invalid_tx_sizes";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    if ((tx.surfaceSize > 0U && !tx.surfaceState) ||
        (tx.dynamicSize > 0U && !tx.dynamicState) ||
        (tx.instructionSize > 0U && !tx.instructionData) ||
        (tx.generalSize > 0U && !tx.generalState)) {
        localRes.failureReason = "null_tx_section";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    uint32_t payloadDwords = 0U;
    if (!getRcsBatchPayloadDwordCount(tx.commands, tx.commandDwords, payloadDwords)) {
        localRes.failureReason = "invalid_rcs_batch";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    const uint32_t payloadBytes = payloadDwords * static_cast<uint32_t>(sizeof(uint32_t));
    if (payloadBytes > kMaxBatchBytes) {
        localRes.failureReason = "rcs_batch_too_large";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    const uint32_t surfAligned  = alignUp4K(tx.surfaceSize);
    const uint32_t dynAligned   = alignUp4K(tx.dynamicSize);
    const uint32_t instrAligned = alignUp4K(tx.instructionSize);
    const uint32_t genAligned   = alignUp4K(tx.generalSize);
    const uint32_t batchAligned = alignUp4K(payloadBytes + 8U);
    const uint32_t totalSlice   = surfAligned + dynAligned + instrAligned + genAligned + batchAligned;
    if (totalSlice > kArenaTotalBytes) {
        localRes.failureReason = "arena_slice_exceeded";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    if (fArenaCursor > (kArenaTotalBytes - totalSlice)) {
        fArenaCursor = 0U;
    }
    const uint32_t slotOff = fArenaCursor;
    fArenaCursor += totalSlice;

    const uint32_t surfOff  = slotOff;
    const uint32_t dynOff   = surfOff + surfAligned;
    const uint32_t instrOff = dynOff + dynAligned;
    const uint32_t genOff   = instrOff + instrAligned;
    const uint32_t batchOff = genOff + genAligned;

    const uint64_t surfaceVa = kArenaBaseVa + surfOff;
    const uint64_t dynamicVa = kArenaBaseVa + dynOff;
    const uint64_t instrVa   = kArenaBaseVa + instrOff;
    const uint64_t generalVa = kArenaBaseVa + genOff;
    const uint64_t batchVa   = kArenaBaseVa + batchOff;

    uint32_t *patchedCmds = static_cast<uint32_t *>(allocKernelZero(payloadBytes));
    if (!patchedCmds) {
        localRes.failureReason = "oom_tx_cmd_copy";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }
    memcpy(patchedCmds, tx.commands, payloadBytes);

    if (tx.patchSba) {
        uint32_t off = 0U;
        while (off < payloadDwords) {
            const uint32_t hdr = patchedCmds[off];
            const uint32_t pktLen = getRcsAllowedPacketDwordCount(hdr);
            if (pktLen == 0U || pktLen > (payloadDwords - off)) {
                break;
            }
            if (hdr == kRcsStateBaseAddress) {
                constexpr uint64_t kFlags = 0x11ULL; // MOCS=1 | ModifyEnable=1
                const uint64_t genVal = generalVa | kFlags;
                const uint64_t surVal = surfaceVa | kFlags;
                const uint64_t dynVal = dynamicVa | kFlags;
                const uint64_t insVal = instrVa   | kFlags;
                patchedCmds[off + 1U]  = static_cast<uint32_t>(genVal);
                patchedCmds[off + 2U]  = static_cast<uint32_t>(genVal >> 32U);
                patchedCmds[off + 4U]  = static_cast<uint32_t>(surVal);
                patchedCmds[off + 5U]  = static_cast<uint32_t>(surVal >> 32U);
                patchedCmds[off + 6U]  = static_cast<uint32_t>(dynVal);
                patchedCmds[off + 7U]  = static_cast<uint32_t>(dynVal >> 32U);
                patchedCmds[off + 10U] = static_cast<uint32_t>(insVal);
                patchedCmds[off + 11U] = static_cast<uint32_t>(insVal >> 32U);
                patchedCmds[off + 12U] = 0x00010001U; // 64 KB General
                patchedCmds[off + 13U] = 0x00010001U; // 64 KB Dynamic
                patchedCmds[off + 15U] = 0x00010001U; // 64 KB Instruction
            }
            off += pktLen;
        }
    }

    if (!validateRcsBatchCommands(patchedCmds, payloadDwords)) {
        freeKernelBuf(patchedCmds, payloadBytes);
        localRes.failureReason = "unsupported_rcs_command";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    const uint32_t endDwords[2] = { kRcsMiBatchBufferEnd, kRcsMiNoop };
    bool writeOk = true;
    if (tx.surfaceSize > 0U)     { writeOk = writeOk && writeArenaBytes(surfOff, tx.surfaceState, tx.surfaceSize); }
    if (tx.dynamicSize > 0U)     { writeOk = writeOk && writeArenaBytes(dynOff, tx.dynamicState, tx.dynamicSize); }
    if (tx.instructionSize > 0U) { writeOk = writeOk && writeArenaBytes(instrOff, tx.instructionData, tx.instructionSize); }
    if (tx.generalSize > 0U)     { writeOk = writeOk && writeArenaBytes(genOff, tx.generalState, tx.generalSize); }
    writeOk = writeOk && writeArenaBytes(batchOff, patchedCmds, payloadBytes) &&
                         writeArenaBytes(batchOff + payloadBytes, endDwords, sizeof(endDwords)) &&
                         flushArenaRange(slotOff, totalSlice);

    freeKernelBuf(patchedCmds, payloadBytes);
    if (!writeOk) {
        localRes.failureReason = "arena_write_failed";
        if (outResult) { *outResult = localRes; }
        unlockSubmit();
        return false;
    }

    const bool ok = executeRcsBatchBuffer(batchVa, nullptr, 0U, &localRes);
    if (outResult) { *outResult = localRes; }
    unlockSubmit();
    return ok;
}

bool IntelXeCommandSubmit::uploadRcsStateHeap(uint32_t byteOffset, const void *data, uint32_t byteSize) {
    lockSubmit();
    if (!fInitialized || !fMemMgr || fRcsHeapMemId == 0 || !data || byteSize == 0 ||
        fGpuMayBeActive) {
        unlockSubmit();
        return false;
    }
    if (byteOffset > kRcsStateHeapBytes || byteSize > (kRcsStateHeapBytes - byteOffset)) {
        unlockSubmit();
        return false;
    }
    const GpuMemoryObject *obj = fMemMgr->getObject(fRcsHeapMemId);
    if (!obj || !obj->cpuVirtAddr) {
        unlockSubmit();
        return false;
    }
    memcpy(static_cast<uint8_t *>(obj->cpuVirtAddr) + byteOffset, data, byteSize);
    const bool ok = fMemMgr->flushCpuCacheRange(fRcsHeapMemId, byteOffset, byteSize);
    unlockSubmit();
    return ok;
}

bool IntelXeCommandSubmit::mapUserSurfacePages(const uint64_t *physAddrs,
                                               uint32_t pageCount,
                                               uint32_t &outSlot,
                                               uint64_t &outGpuVa,
                                               PpgttCachePolicy policy) {
    lockSubmit();
    outSlot = 0;
    outGpuVa = 0;
    if (!fInitialized || !fUserSurfaces || !physAddrs || pageCount == 0 ||
        pageCount > kMaxUserSurfacePages || fGpuMayBeActive) {
        unlockSubmit();
        return false;
    }
    if (fPpgttTlbDirty && !invalidateGpuTlbs()) {
        unlockSubmit();
        return false;
    }
    uint32_t freeSlot = kMaxUserSurfaces;
    for (uint32_t i = 0; i < kMaxUserSurfaces; ++i) {
        if (!fUserSurfaces[i].inUse) {
            freeSlot = i;
            break;
        }
    }
    if (freeSlot >= kMaxUserSurfaces) {
        unlockSubmit();
        return false;
    }

    uint64_t va = 0ULL;
    if (!fPpgtt.allocateVaRange(pageCount, 1U, va)) {
        unlockSubmit();
        return false;
    }
    if (!fPpgtt.mapPhysicalPages4K(va, physAddrs, pageCount, policy)) {
        (void)fPpgtt.freeVaRange(va, pageCount);
        unlockSubmit();
        return false;
    }

    fUserSurfaces[freeSlot].gpuVa     = va;
    fUserSurfaces[freeSlot].pageCount = pageCount;
    fUserSurfaces[freeSlot].mapped    = true;
    fUserSurfaces[freeSlot].inUse     = true;
    fPpgttTlbDirty = true;
    (void)invalidateGpuTlbs();
    outSlot  = freeSlot + 1U;
    outGpuVa = va;
    unlockSubmit();
    return true;
}

bool IntelXeCommandSubmit::unmapUserSurface(uint32_t slot) {
    lockSubmit();
    if (!fInitialized || !fUserSurfaces || slot == 0 || slot > kMaxUserSurfaces) {
        unlockSubmit();
        return false;
    }
    const uint32_t idx = slot - 1U;
    if (!fUserSurfaces[idx].inUse || fUserSurfaces[idx].pageCount == 0U || fGpuMayBeActive) {
        unlockSubmit();
        return false;
    }
    if (fPpgttTlbDirty && !invalidateGpuTlbs()) {
        unlockSubmit();
        return false;
    }
    if (fUserSurfaces[idx].mapped) {
        if (!fPpgtt.unmapRange4K(fUserSurfaces[idx].gpuVa, fUserSurfaces[idx].pageCount)) {
            unlockSubmit();
            return false;
        }
        fUserSurfaces[idx].mapped = false;
        fPpgttTlbDirty = true;
        if (!invalidateGpuTlbs()) {
            unlockSubmit();
            return false;
        }
    }
    (void)fPpgtt.freeVaRange(fUserSurfaces[idx].gpuVa, fUserSurfaces[idx].pageCount);
    fUserSurfaces[idx] = {};
    unlockSubmit();
    return true;
}

uint32_t IntelXeCommandSubmit::mappedUserSurfaceCount() const {
    lockSubmit();
    uint32_t count = 0;
    if (fUserSurfaces) {
        for (uint32_t i = 0; i < kMaxUserSurfaces; ++i) {
            if (fUserSurfaces[i].inUse) {
                ++count;
            }
        }
    }
    unlockSubmit();
    return count;
}

} // namespace IntelXe
