#include "IntelXeCommandSubmit.hpp"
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

    uint32_t memId = 0;
    if (!memMgr->allocate(static_cast<uint64_t>(kContextPages) * kGgttPageSize, kGgttPageSize,
                          MemoryUsage::CommandBuffer,
                          MemFlags::CpuVisible | MemFlags::GpuVisible,
                          memId)) {
        fPpgtt.shutdown();
        return false;
    }
    const GpuMemoryObject *obj = memMgr->getObject(memId);
    if (!obj || !obj->cpuVirtAddr) {
        memMgr->release(memId);
        fPpgtt.shutdown();
        return false;
    }
    memset(obj->cpuVirtAddr, 0, static_cast<size_t>(obj->sizeBytes));

    for (uint32_t i = 0; i < kContextPages; ++i) {
        const uint64_t phys = memMgr->getPagePhysAddr(memId, i);
        uint64_t pte = 0;
        if (phys == 0 ||
            !IntelXeGGTT::encodePte(phys, GgttCachePolicy::Uncached, true, pte) ||
            !ggttBackend->writePte(ggttBaseEntry + i, pte)) {
            for (uint32_t j = 0; j < i; ++j) {
                ggttBackend->writePte(ggttBaseEntry + j, 0ULL);
            }
            ggttBackend->flushTlb();
            memMgr->release(memId);
            fPpgtt.shutdown();
            return false;
        }
    }
    if (!ggttBackend->flushTlb()) {
        for (uint32_t i = 0; i < kContextPages; ++i) {
            ggttBackend->writePte(ggttBaseEntry + i, 0ULL);
        }
        memMgr->release(memId);
        fPpgtt.shutdown();
        return false;
    }

    fMmio          = mmio;
    fGgtt          = ggttBackend;
    fMemMgr        = memMgr;
    fMemId         = memId;
    fGgttBaseEntry = ggttBaseEntry;
    fFbMemObjId    = fbMemObjId;
    fFbStrideBytes = fbStrideBytes;
    fSubmitSeq     = 0;
    fInitialized   = true;
    return true;
}

void IntelXeCommandSubmit::shutdown() {
    if (fInitialized && fGgtt && fGgtt->isWritable() && fGgttBaseEntry != 0) {
        for (uint32_t i = 0; i < kContextPages; ++i) {
            fGgtt->writePte(fGgttBaseEntry + i, 0ULL);
        }
        fGgtt->flushTlb();
    }
    if (fMemMgr && fMemMgr->isInitialized() && fMemId != 0) {
        fMemMgr->release(fMemId);
    }
    fPpgtt.shutdown();
    fMmio          = nullptr;
    fGgtt          = nullptr;
    fMemMgr        = nullptr;
    fMemId         = 0;
    fGgttBaseEntry = 0;
    fFbMemObjId    = 0;
    fFbStrideBytes = 0;
    fSubmitSeq     = 0;
    fInitialized   = false;
}

bool IntelXeCommandSubmit::submitBlitBatch(const XeBlitRect *rects,
                                           uint32_t count,
                                           BcsSubmitResult *outResult) {
    BcsSubmitResult localRes {};
    localRes.ppgttMapped = fInitialized;

    if (!fInitialized || !fMmio || !fMemMgr || !fMmio->isWritable()) {
        localRes.failureReason = "ctx_not_initialized";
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

    // Layout inside fMemId (8 pages = 32 KB):
    //   Page 0      : Global HWSP
    //   Pages 1..4  : Ring Buffer (16 KB = 4096 DWORDS)
    //   Page 5      : Scratch / Fence page
    //   Page 6      : LRCA Page 0 (PPHWSP)
    //   Page 7      : LRCA Page 1 (Register State Context)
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

    // 2. Hardware 2D Blits: XY_COLOR_BLT via 48-bit PPGTT
    const uint32_t br13 = 0x03F00000U | (fFbStrideBytes & 0xFFFFU);
    const uint32_t fbLo = static_cast<uint32_t>(kFbPpgttVa & 0xFFFFFFFFULL);
    const uint32_t fbHi = static_cast<uint32_t>(kFbPpgttVa >> 32);

    for (uint32_t r = 0; r < count; ++r) {
        const XeBlitRect &rc = rects[r];
        if (rc.x2 <= rc.x1 || rc.y2 <= rc.y1 || rc.x2 > 1920U || rc.y2 > 1080U) {
            continue;
        }
        ring[idx++] = 0x54300005U; // XY_COLOR_BLT, 32bpp RGBA, 7 DWORDS (len = 5)
        ring[idx++] = br13;
        ring[idx++] = (static_cast<uint32_t>(rc.y1) << 16) | static_cast<uint32_t>(rc.x1);
        ring[idx++] = (static_cast<uint32_t>(rc.y2) << 16) | static_cast<uint32_t>(rc.x2);
        ring[idx++] = fbLo;
        ring[idx++] = fbHi;
        ring[idx++] = rc.color;
    }

    if ((idx & 1U) != 0U) {
        ring[idx++] = 0x00000000U; // MI_NOOP for 8-byte alignment
    }

    // 3. MI_FLUSH_DW -> scratch[2] (QWORD aligned +8, Global GTT bit 2)
    ring[idx++] = 0x13004002U;
    ring[idx++] = (scratchGgtt + 8U) | (1U << 2);
    ring[idx++] = 0U;
    ring[idx++] = fence1;

    if ((idx & 1U) != 0U) {
        ring[idx++] = 0x00000000U;
    }
    const uint32_t tailBytes = idx * 4U;
    localRes.tailWritten = tailBytes;

    // 4. Populate Gen12 BCS0 Register State Context (16 KB ring: (4-1)<<12 | 1 = 0x3001)
    memset(lrcState, 0, 256U);
    uint32_t c = 0;
    lrcState[c++] = 0x00000000U;
    lrcState[c++] = 0x1100101BU; // MI_LRI (14 pairs)
    lrcState[c++] = 0x22244U; lrcState[c++] = 0x00090009U; // CTX_CONTEXT_CONTROL
    lrcState[c++] = 0x22034U; lrcState[c++] = 0x00000000U; // RING_HEAD = 0
    lrcState[c++] = 0x22030U; lrcState[c++] = tailBytes;   // RING_TAIL
    lrcState[c++] = 0x22038U; lrcState[c++] = ringGgtt;    // RING_BUFFER_START
    lrcState[c++] = 0x2203CU; lrcState[c++] = ((kRingPages - 1U) << 12) | 0x00000001U; // 16 KB ring, Enable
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

    lrcState[c++] = 0x11001013U; // MI_LRI (10 pairs)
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
    lrcState[c++] = 0x05000000U; // MI_BATCH_BUFFER_END

    fMemMgr->flushCpuCache(fMemId);

    // 5. Acquire GT Forcewake and submit to BCS0 via ELSQ0 + EL_CR
    if (!IntelXeGT::acquireForcewake(*fMmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9)) {
        localRes.failureReason = "forcewake_gt_failed";
        if (outResult) { *outResult = localRes; }
        return false;
    }

    (void)fMmio->read32(Regs::kBcs0RingHead, localRes.headBefore);
    (void)fMmio->write32(Regs::kBcs0RingHwsPga, hwspGgtt);
    (void)fMmio->write32(Regs::kBcs0RingModeGen7, Regs::kRingModeRunListSet);

    const uint32_t descLo = (lrcaGgtt & 0xFFFFF000U) | 0x00000139U;
    const uint32_t descHi = (seq & 0x000FFFFFU) | 1U;

    const bool wLo = fMmio->write32(Regs::kBcs0ExeclistSq0Lo, descLo);
    const bool wHi = fMmio->write32(Regs::kBcs0ExeclistSq0Hi, descHi);
    const bool wCr = fMmio->write32(Regs::kBcs0ExeclistCtrl, 0x00000001U);
    localRes.submitted = (wLo && wHi && wCr);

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

    if (!localRes.fenceOk) {
        localRes.failureReason = localRes.headAdvanced ? "head_ok_fence_mismatch" : "execlist_timeout";
    }
    if (outResult) {
        *outResult = localRes;
    }
    return localRes.fenceOk;
}

bool IntelXeCommandSubmit::runBcsSmokeTest(IMmioAccessor &mmio,
                                           IGgttBackend &ggttBackend,
                                           IntelXeMemoryManager &memMgr,
                                           uint32_t ggttBaseEntry,
                                           uint32_t fbMemObjId,
                                           uint32_t fbPageCount,
                                           uint32_t fbStrideBytes,
                                           BcsSubmitResult &outResult) {
    outResult = {};
    IntelXeCommandSubmit ctx {};
    if (!ctx.initialize(&mmio, &ggttBackend, &memMgr, ggttBaseEntry,
                        fbMemObjId, fbPageCount, fbStrideBytes)) {
        outResult.failureReason = "ctx_init_failed";
        return false;
    }

    const XeBlitRect rect {760U, 440U, 1160U, 640U, 0x00FF8000U};
    const bool ok = ctx.submitBlitBatch(&rect, 1U, &outResult);

    if (fbMemObjId != 0 && fbStrideBytes >= 4000U) {
        const GpuMemoryObject *fbObj = memMgr.getObject(fbMemObjId);
        if (fbObj && fbObj->cpuVirtAddr) {
            const uint64_t pixOff = 540ULL * static_cast<uint64_t>(fbStrideBytes) + 960ULL * 4ULL;
            if (pixOff + 4ULL <= fbObj->sizeBytes) {
                const volatile uint32_t *pixPtr =
                    reinterpret_cast<const volatile uint32_t *>(
                        static_cast<const uint8_t *>(fbObj->cpuVirtAddr) + pixOff);
                invalidateCacheLine(pixPtr);
                outResult.centerPixel = *pixPtr;
            }
        }
    }

    ctx.shutdown();
    return ok;
}

} // namespace IntelXe
