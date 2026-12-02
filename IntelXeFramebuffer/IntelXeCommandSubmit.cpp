#include "IntelXeCommandSubmit.hpp"
#include "../Shared/IntelXeRcsBatchValidation.hpp"
#include "IntelXeGT.hpp"
#include "IntelXeRegisters.hpp"

#ifdef KERNEL
#include <IOKit/IOLib.h>
#include <string.h>
#else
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

} // namespace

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

    if (!fPpgtt.initialize(memMgr)) {
        return false;
    }
    if (!fPpgtt.mapMemoryObject(kFbPpgttVa, *memMgr, fbMemObjId, fbPageCount)) {
        fPpgtt.shutdown();
        return false;
    }

    // Stage M.1: Allocate and map 64 KB 48-bit PPGTT 3D State & Instruction Heap (optional non-fatal fallback if OOM)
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

    auto releaseRcsHeap = [&]() {
        if (rcsHeapMemId != 0) {
            memMgr->release(rcsHeapMemId);
            rcsHeapMemId = 0;
        }
    };

    uint32_t memId = 0;
    if (!memMgr->allocate(static_cast<uint64_t>(kContextPages) * kGgttPageSize, kGgttPageSize,
                          MemoryUsage::CommandBuffer,
                          MemFlags::CpuVisible | MemFlags::GpuVisible,
                          memId)) {
        releaseRcsHeap();
        fPpgtt.shutdown();
        return false;
    }
    const GpuMemoryObject *obj = memMgr->getObject(memId);
    if (!obj || !obj->cpuVirtAddr) {
        memMgr->release(memId);
        releaseRcsHeap();
        fPpgtt.shutdown();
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

    // Refuse to overwrite valid live GGTT mappings, while allowing uninitialized
    // upper-aperture UEFI GSM DRAM entries (!valid or reserved bits set).
    auto isSafeToClaimPte = [](uint64_t pte, uint32_t entry) {
        if (pte == 0ULL) {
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
            releaseRcsHeap();
            fPpgtt.shutdown();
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
                releaseRcsHeap();
            }
            fPpgtt.shutdown();
            return false;
        }
    }

    // Optional Double Buffering: allocate second framebuffer only when its
    // complete GGTT range is readable and exactly unmapped.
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
            releaseRcsHeap();
        }
        fPpgtt.shutdown();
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
    fShowingBack     = false;
    fPpgttTlbDirty   = true; // Initial PPGTT tables must be invalidated before the first engine submission.
    fInitialized     = true;
    return true;
}

void IntelXeCommandSubmit::shutdown() {
    bool cleanupOk = !fGpuMayBeActive;
    const bool hasBackMapping = fDoubleBuffered && fBackGgttEntry != 0;
    const bool hasContextMapping = fInitialized && fGgttBaseEntry != 0;
    if (cleanupOk && fInitialized && fPpgtt.isInitialized()) {
        // The page-table backing itself is about to be released. Do not free it
        // until both Gen12 engine TLBs have acknowledged invalidation.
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
            // A stale GGTT translation may still reference command or back-buffer
            // pages. Pin all backing descriptors instead of returning them to VM.
            fMemMgr->abandonAndPinAll();
        } else {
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
    for (uint32_t i = 0; i < kMaxUserSurfaces; ++i) {
        fUserSurfPages[i] = 0;
        fUserSurfMapped[i] = false;
    }
    fPpgttTlbDirty   = false;
    fDoubleBuffered  = false;
    fShowingBack     = false;
    fGpuMayBeActive  = false;
    fMocsInitialized = false;
    fInitialized     = false;
}

bool IntelXeCommandSubmit::submitBlitBatch(const XeBlitRect *rects,
                                           uint32_t count,
                                           bool flipAfterSubmit,
                                           BcsSubmitResult *outResult) {
    BcsSubmitResult localRes {};
    localRes.ppgttMapped    = fInitialized;
    localRes.doubleBuffered = fDoubleBuffered;

    if (!fInitialized || !fMmio || !fMemMgr || !fMmio->isWritable()) {
        localRes.failureReason = "ctx_not_initialized";
        if (outResult) { *outResult = localRes; }
        return false;
    }
    if (fGpuMayBeActive) {
        localRes.failureReason = "gpu_not_idle";
        if (outResult) { *outResult = localRes; }
        return false;
    }
    if (fPpgttTlbDirty && !invalidateGpuTlbs()) {
        localRes.failureReason = "ppgtt_tlb_invalidate_failed";
        if (outResult) { *outResult = localRes; }
        return false;
    }
    if (count > kMaxBatchRects || (count > 0 && !rects)) {
        localRes.failureReason = "invalid_batch_count";
        if (outResult) { *outResult = localRes; }
        return false;
    }

    const GpuMemoryObject *obj = fMemMgr->getObject(fMemId);
    if (!obj || !obj->cpuVirtAddr) {
        localRes.failureReason = "ctx_no_va";
        if (outResult) { *outResult = localRes; }
        return false;
    }

    // Choose render target: when flipping with Double Buffering, draw into the offscreen buffer!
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

    // 1. MI_STORE_DATA_IMM -> scratch[0]
    ring[idx++] = 0x10400002U;
    ring[idx++] = scratchGgtt;
    ring[idx++] = 0U;
    ring[idx++] = fence0;

    // 2. Hardware 2D Blits: XY_COLOR_BLT via 48-bit PPGTT into target buffer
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

    // 3. MI_FLUSH_DW -> scratch[2]
    ring[idx++] = 0x13004002U;
    ring[idx++] = (scratchGgtt + 8U) | (1U << 2);
    ring[idx++] = 0U;
    ring[idx++] = fence1;

    if ((idx & 1U) != 0U) {
        ring[idx++] = 0x00000000U;
    }
    const uint32_t tailBytes = idx * 4U;
    localRes.tailWritten = tailBytes;

    // 4. Populate Gen12 BCS0 Register State Context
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
    // Treat a failed doorbell write as ambiguous and retain all GPU-visible memory.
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

    (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);

    // Hardware VSync Page Flip: switch PLANE_SURF_A and require the live
    // surface register to confirm the transition before changing buffer ownership.
    bool flipConfirmed = !(flipAfterSubmit && fDoubleBuffered);
    if (localRes.fenceOk && flipAfterSubmit && fDoubleBuffered) {
        const uint32_t flipReg = targetGgttOffset & Regs::kPlaneSurfAddrMask;
        if (fMmio->write32(Regs::kPlaneSurfA, flipReg)) {
            for (uint32_t p = 0; p < 125U; ++p) { // up to ~25 ms (1.5 frames at 60 Hz)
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
        // If scanout ownership is ambiguous, block further rendering and keep
        // both buffers pinned until the controller is reinitialized.
        fGpuMayBeActive = !flipConfirmed;
        if (!flipConfirmed) {
            localRes.failureReason = "page_flip_timeout";
        }
    } else {
        localRes.failureReason = localRes.headAdvanced ? "head_ok_fence_mismatch" : "execlist_timeout";
    }
    if (outResult) {
        *outResult = localRes;
    }
    return localRes.fenceOk && flipConfirmed;
}

bool IntelXeCommandSubmit::initializeRcsMocs() {
    if (fMocsInitialized) return true;
    if (!fMmio || !fMmio->isWritable()) return false;

    // Tiger Lake MOCS#1 is the PTE-derived policy used by the Gen12 SBA.
    // Index 0 is reserved; initialize it to the same safe fallback.
    const bool mocs0 = fMmio->write32(Regs::kGen12GlobalMocs0,
                                      Regs::kGen12MocsPteControl);
    const bool mocs1 = fMmio->write32(Regs::kGen12GlobalMocs1,
                                      Regs::kGen12MocsPteControl);
    const bool l3cc = fMmio->write32(Regs::kGen9LncfcMocs0,
                                    Regs::kGen12MocsPteL3ccPair);
    const bool l3alloc = fMmio->write32(Regs::kGen12L3Alloc,
                                        (88U << 25) | (32U << 1));
    const bool ffMode2 = fMmio->write32(Regs::kGen12FfMode2, 0xE004E000U);
    const bool csDbg2  = fMmio->write32(Regs::kGen12CsDebugMode2, 0x00020002U);
    fMocsInitialized = mocs0 && mocs1 && l3cc && l3alloc && ffMode2 && csDbg2;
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
        // Gen12 invalidation normally completes well below 100 us. Allow 4 ms
        // for a slow or power-transitioning device, and fail closed on MMIO errors.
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

bool IntelXeCommandSubmit::runRcsSmokeTest(RcsSubmitResult &outResult) {
    outResult = {};
    if (!fInitialized || !fMmio || !fMemMgr || !fMmio->isWritable()) {
        outResult.failureReason = "ctx_not_initialized";
        return false;
    }
    if (fGpuMayBeActive) {
        outResult.failureReason = "gpu_not_idle";
        return false;
    }
    if (fPpgttTlbDirty && !invalidateGpuTlbs()) {
        outResult.failureReason = "ppgtt_tlb_invalidate_failed";
        return false;
    }
    const GpuMemoryObject *obj = fMemMgr->getObject(fMemId);
    if (!obj || !obj->cpuVirtAddr) {
        outResult.failureReason = "ctx_no_va";
        return false;
    }

    const uint32_t hwspGgtt    = (fGgttBaseEntry + 0U) << kGgttPageShift;
    const uint32_t ringGgtt    = (fGgttBaseEntry + 1U) << kGgttPageShift;
    const uint32_t scratchGgtt = (fGgttBaseEntry + 5U) << kGgttPageShift;
    const uint32_t lrcaGgtt    = (fGgttBaseEntry + 8U) << kGgttPageShift; // Dedicated RCS0 LRCA
    const uint64_t pml4Phys    = fPpgtt.pml4PhysAddr();

    uint8_t *baseVa = static_cast<uint8_t *>(obj->cpuVirtAddr);
    uint32_t *ring     = reinterpret_cast<uint32_t *>(baseVa + 1U * kGgttPageSize);
    volatile uint32_t *scratch = reinterpret_cast<volatile uint32_t *>(baseVa + 5U * kGgttPageSize);
    uint32_t *lrcState = reinterpret_cast<uint32_t *>(baseVa + 9U * kGgttPageSize);

    scratch[0] = 0U;
    scratch[2] = 0U;

    uint32_t idx = 0;
    // 1. MI_STORE_DATA_IMM -> scratch[0] = 0x3D3D0001
    ring[idx++] = 0x10400002U;
    ring[idx++] = scratchGgtt;
    ring[idx++] = 0U;
    ring[idx++] = kRcsMagic0;

    // 2. Gen12 PIPE_CONTROL (6 DWORDS, len=4): GGTT (bit 24) + CS Stall (bit 20) + Post-Sync Write Imm (bit 14)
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

    // Populate Gen12 RCS0 Register State Context (base 0x02000)
    memset(lrcState, 0, 256U);
    uint32_t c = 0;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x1100101BU; // MI_LRI (14 pairs)
    lrcState[c++] = 0x02244U; lrcState[c++] = 0x00090009U; // CTX_CONTEXT_CONTROL
    lrcState[c++] = 0x02034U; lrcState[c++] = 0x00000000U; // RING_HEAD
    lrcState[c++] = 0x02030U; lrcState[c++] = tailBytes;   // RING_TAIL
    lrcState[c++] = 0x02038U; lrcState[c++] = ringGgtt;    // RING_BUFFER_START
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

    lrcState[c++] = 0x11001013U; // MI_LRI (10 pairs)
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
        return false;
    }

    const bool fwGt = IntelXeGT::acquireForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
    const bool fwRn = IntelXeGT::acquireForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
    if (!fwGt || !fwRn) {
        if (fwRn) { IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9); }
        if (fwGt) { IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9); }
        outResult.failureReason = "forcewake_render_failed";
        return false;
    }
    if (!initializeRcsMocs()) {
        outResult.failureReason = "rcs_mocs_init_failed";
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
        return false;
    }

    const bool setupOk = fMmio->write32(Regs::kRcs0RingHwsPga, hwspGgtt) &&
                         fMmio->write32(Regs::kRcs0RingModeGen7, Regs::kRingModeRunListSet);
    const uint32_t descLo = (lrcaGgtt & 0xFFFFF000U) | 0x00000139U;
    const uint32_t descHi = 0x00000002U; // Context ID 2 for RCS0
    const bool wLo = setupOk && fMmio->write32(Regs::kRcs0ExeclistSq0Lo, descLo);
    const bool wHi = wLo && fMmio->write32(Regs::kRcs0ExeclistSq0Hi, descHi);
    if (!wHi) {
        outResult.failureReason = "rcs_context_program_failed";
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
        (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
        return false;
    }
    // A failed MMIO write to the submit doorbell is ambiguous: quarantine the
    // context rather than assuming that the engine did not accept the request.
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

    uint32_t iaV = 0, iaP = 0, vsInv = 0, psInv = 0;
    (void)fMmio->read32(0x002300U, iaV);
    (void)fMmio->read32(0x002310U, iaP);
    (void)fMmio->read32(0x002320U, vsInv);
    (void)fMmio->read32(0x002348U, psInv);
#ifdef KERNEL
    IOLog("[IntelXeRcsDiag] fenceOk=%d headAfter=%u IA_V=%u IA_P=%u VS=%u PS=%u\n",
          outResult.fenceOk ? 1 : 0, outResult.headAfter,
          iaV, iaP, vsInv, psInv);
#endif

    (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
    (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);

    if (outResult.fenceOk) {
        fGpuMayBeActive = false;
    } else {
        outResult.failureReason = outResult.headAdvanced ? "rcs_head_ok_fence_mismatch" : "rcs_execlist_timeout";
    }
    return outResult.fenceOk;
}

bool IntelXeCommandSubmit::submitRcsBatch(const uint32_t *dwords, uint32_t dwordCount,
                                          RcsSubmitResult *outResult) {
    RcsSubmitResult localRes {};
    if (!fInitialized || !fMmio || !fMemMgr || !fMmio->isWritable()) {
        localRes.failureReason = "ctx_not_initialized";
        if (outResult) { *outResult = localRes; }
        return false;
    }
    if (fGpuMayBeActive) {
        localRes.failureReason = "gpu_not_idle";
        if (outResult) { *outResult = localRes; }
        return false;
    }
    if (fPpgttTlbDirty && !invalidateGpuTlbs()) {
        localRes.failureReason = "ppgtt_tlb_invalidate_failed";
        if (outResult) { *outResult = localRes; }
        return false;
    }
    uint32_t payloadDwordCount = 0U;
    if (!getRcsBatchPayloadDwordCount(dwords, dwordCount, payloadDwordCount)) {
        localRes.failureReason = "invalid_rcs_batch";
        if (outResult) { *outResult = localRes; }
        return false;
    }
    if (!validateRcsBatchCommands(dwords, payloadDwordCount)) {
        localRes.failureReason = "unsupported_rcs_command";
        if (outResult) { *outResult = localRes; }
        return false;
    }
    const uint32_t ringCapacityDwords =
        (kRingPages * kGgttPageSize) / static_cast<uint32_t>(sizeof(uint32_t));
    uint32_t expectedRingDwords = 0U;
    if (!getRcsBatchRingDwordCount(payloadDwordCount, ringCapacityDwords,
                                   expectedRingDwords)) {
        localRes.failureReason = "rcs_ring_capacity_exceeded";
        if (outResult) { *outResult = localRes; }
        return false;
    }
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

    // Place 3D pipeline commands into the 8 KB GGTT Batch Buffer (Pages 6-7).
    // Note: on Gen8-Gen12 MI_BATCH_BUFFER_START, bit 8 = 0 selects GGTT (bit 8 = 1 is PPGTT).
    for (uint32_t i = 0; i < payloadDwordCount; ++i) {
        bb[i] = dwords[i];
    }
    bb[payloadDwordCount] = 0x05000000U; // MI_BATCH_BUFFER_END

    uint32_t idx = 0;
    ring[idx++] = 0x00800000U; // MI_SET_PREDICATE (OFF)
    ring[idx++] = 0x18800001U; // MI_BATCH_BUFFER_START (GGTT = bit 8 = 0)
    ring[idx++] = bbGgtt;
    ring[idx++] = 0U;

    // Store IA_VERTICES_COUNT (0x2300) in-ring to scratch[4] (GGTT)
    scratch[4] = 0xDEADBEEFU;
    ring[idx++] = 0x12400002U;
    ring[idx++] = 0x00002300U;
    ring[idx++] = scratchGgtt + 16U;
    ring[idx++] = 0U;

    // Append MI_STORE_DATA_IMM -> scratch[0] = fence0
    ring[idx++] = 0x10400002U;
    ring[idx++] = scratchGgtt;
    ring[idx++] = 0U;
    ring[idx++] = fence0;

    // Append Gen12 PIPE_CONTROL: GGTT(24) + CS Stall(20) + RT Flush(12) + Post-Sync Write Imm(14)
    ring[idx++] = 0x7A000004U;
    ring[idx++] = 0x01105000U;
    ring[idx++] = scratchGgtt + 8U;
    ring[idx++] = 0U;
    ring[idx++] = fence1;
    ring[idx++] = 0U;

    if ((idx & 1U) != 0U) {
        ring[idx++] = 0x00000000U;
    }
    if (idx > ringCapacityDwords) {
        localRes.failureReason = "rcs_ring_size_mismatch";
        if (outResult) { *outResult = localRes; }
        return false;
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
    // If the doorbell write reports failure, the hardware acceptance state is
    // unknown. Keep all context and backing memory quarantined.
    fGpuMayBeActive = true;
    const bool wCr = fMmio->write32(Regs::kRcs0ExeclistCtrl, 0x00000001U);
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

    (void)fMmio->read32(Regs::kRcs0RingHead, localRes.headAfter);
    localRes.headAdvanced = ((localRes.headAfter & 0x001FFFFCU) == tailBytes);

    {
        uint32_t iaV = 0, iaP = 0, vsInv = 0, psInv = 0, ff2 = 0, l3a = 0;
        (void)fMmio->read32(0x002300U, iaV);
        (void)fMmio->read32(0x002310U, iaP);
        (void)fMmio->read32(0x002320U, vsInv);
        (void)fMmio->read32(0x002348U, psInv);
        (void)fMmio->read32(Regs::kGen12FfMode2, ff2);
        (void)fMmio->read32(Regs::kGen12L3Alloc, l3a);
#ifdef KERNEL
        IOLog("[IntelXeRcs] fenceOk=%d headAfter=%u IA_V=%u(ring=0x%x) IA_P=%u VS=%u PS=%u ff2=0x%x l3a=0x%x\n",
              localRes.fenceOk ? 1 : 0, localRes.headAfter, iaV, scratch[4], iaP, vsInv, psInv, ff2, l3a);
#endif
    }

    if (localRes.fenceOk) {
        fRcsSubmitSeq = seq;
        fGpuMayBeActive = false;
    } else {
        uint32_t acthd = 0, instdone = 0;
        (void)fMmio->read32(0x00002074U, acthd);
        (void)fMmio->read32(0x0000206CU, instdone);
#ifdef KERNEL
        IOLog("[IntelXeRCS] timeout: head=0x%x tail=0x%x acthd=0x%x instdone=0x%x s0=0x%x s2=0x%x -> resetting RCS0 (GDRST)\n",
              localRes.headAfter, tailBytes, acthd, instdone, localRes.scratch0, localRes.scratch1);
#endif
        // Reset is only considered successful after both engine-reset and
        // render-domain reset acknowledgements have been observed. Never mark
        // the context idle merely because reset requests were issued.
        bool ringResetDone = false;
        bool renderResetDone = false;
        bool resetOk = fMmio->write32(0x000020D0U, 0x00010001U); // RING_RESET_CTL
        if (resetOk) {
            for (uint32_t r = 0; r < 200U; ++r) {
                uint32_t rctl = 0;
                if (!fMmio->read32(0x000020D0U, rctl)) {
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
        if (resetOk && fMmio->write32(0x0000941CU, 0x00000002U)) { // GEN6_GDRST: GRDOM_RENDER
            for (uint32_t r = 0; r < 200U; ++r) {
                uint32_t gdrst = 0;
                if (!fMmio->read32(0x0000941CU, gdrst)) {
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
        if (!fMmio->write32(0x000020D0U, 0x00010000U)) { // Clear RESET_REQUEST
            resetOk = false;
        }
        fGpuMayBeActive = !resetOk;
        localRes.failureReason = resetOk
            ? (localRes.headAdvanced ? "rcs_head_ok_fence_mismatch" : "rcs_execlist_timeout")
            : "rcs_reset_unconfirmed";
    }

    (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
    (void)IntelXeGT::releaseForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);

    if (outResult) { *outResult = localRes; }
    return localRes.fenceOk;
}

bool IntelXeCommandSubmit::uploadRcsStateHeap(uint32_t byteOffset, const void *data, uint32_t byteSize) {
    if (!fInitialized || !fMemMgr || fRcsHeapMemId == 0 || !data || byteSize == 0 ||
        fGpuMayBeActive) {
        return false;
    }
    if (byteOffset > kRcsStateHeapBytes || byteSize > (kRcsStateHeapBytes - byteOffset)) {
        return false;
    }
    const GpuMemoryObject *obj = fMemMgr->getObject(fRcsHeapMemId);
    if (!obj || !obj->cpuVirtAddr) {
        return false;
    }
    memcpy(static_cast<uint8_t *>(obj->cpuVirtAddr) + byteOffset, data, byteSize);
    return fMemMgr->flushCpuCache(fRcsHeapMemId);
}

bool IntelXeCommandSubmit::mapUserSurfacePages(const uint64_t *physAddrs,
                                               uint32_t pageCount,
                                               uint32_t &outSlot,
                                               uint64_t &outGpuVa) {
    outSlot = 0;
    outGpuVa = 0;
    if (!fInitialized || !physAddrs || pageCount == 0 || pageCount > kMaxUserSurfacePages ||
        fGpuMayBeActive) {
        return false;
    }
    if (fPpgttTlbDirty && !invalidateGpuTlbs()) {
        return false;
    }
    uint32_t freeSlot = kMaxUserSurfaces;
    for (uint32_t i = 0; i < kMaxUserSurfaces; ++i) {
        if (fUserSurfPages[i] == 0) {
            freeSlot = i;
            break;
        }
    }
    if (freeSlot >= kMaxUserSurfaces) {
        return false;
    }
    const uint64_t va = kUserSurfaceBaseVa + static_cast<uint64_t>(freeSlot) * kUserSurfaceStride;
    if (!fPpgtt.mapPhysicalPages(va, physAddrs, pageCount)) {
        return false;
    }
    fUserSurfPages[freeSlot] = pageCount;
    fUserSurfMapped[freeSlot] = true;
    fPpgttTlbDirty = true;
    // Keep the mapping and its caller-owned prepared descriptor alive if the
    // invalidate times out. The next submit retries the invalidate before use.
    (void)invalidateGpuTlbs();
    outSlot  = freeSlot + 1U; // 1-based handle
    outGpuVa = va;
    return true;
}

bool IntelXeCommandSubmit::unmapUserSurface(uint32_t slot) {
    if (!fInitialized || slot == 0 || slot > kMaxUserSurfaces) {
        return false;
    }
    const uint32_t idx = slot - 1U;
    if (fUserSurfPages[idx] == 0 || fGpuMayBeActive) {
        return false;
    }
    if (fPpgttTlbDirty && !invalidateGpuTlbs()) {
        return false;
    }
    if (fUserSurfMapped[idx]) {
        const uint64_t va = kUserSurfaceBaseVa + static_cast<uint64_t>(idx) * kUserSurfaceStride;
        if (!fPpgtt.unmapRange(va, fUserSurfPages[idx])) {
            return false;
        }
        fUserSurfMapped[idx] = false;
        fPpgttTlbDirty = true;
        if (!invalidateGpuTlbs()) {
            // PTEs are cleared in memory, but keep the descriptor pinned and the
            // slot reserved until a later call confirms the TLB invalidate.
            return false;
        }
    }
    fUserSurfPages[idx] = 0;
    return true;
}

uint32_t IntelXeCommandSubmit::mappedUserSurfaceCount() const {
    uint32_t count = 0;
    for (uint32_t i = 0; i < kMaxUserSurfaces; ++i) {
        if (fUserSurfPages[i] != 0) {
            ++count;
        }
    }
    return count;
}

} // namespace IntelXe
