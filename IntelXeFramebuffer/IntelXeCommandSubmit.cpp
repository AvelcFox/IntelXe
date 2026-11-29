#include "IntelXeCommandSubmit.hpp"
#include "IntelXeGT.hpp"
#include "IntelXePPGTT.hpp"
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

bool IntelXeCommandSubmit::runBcsSmokeTest(IMmioAccessor &mmio,
                                           IGgttBackend &ggttBackend,
                                           IntelXeMemoryManager &memMgr,
                                           uint32_t ggttBaseEntry,
                                           uint32_t fbMemObjId,
                                           uint32_t fbPageCount,
                                           uint32_t fbStrideBytes,
                                           BcsSubmitResult &outResult) {
    outResult = {};
    if (!mmio.isWritable() || !ggttBackend.isWritable() || !memMgr.isInitialized()) {
        outResult.failureReason = "hw_or_mem_not_ready";
        return false;
    }
    static constexpr uint32_t kTotalPages = 5U;
    if (ggttBaseEntry < 0x1000U || (ggttBaseEntry + kTotalPages) > 0x10000U) {
        outResult.failureReason = "invalid_ggtt_base";
        return false;
    }

    // 0. Build 48-bit 4-level PPGTT and map framebuffer surface at kFbPpgttVa (128 MB)
    IntelXePPGTT ppgtt {};
    if (!ppgtt.initialize(&memMgr)) {
        outResult.failureReason = "ppgtt_init_failed";
        return false;
    }
    if (fbMemObjId != 0 && fbPageCount > 0) {
        outResult.ppgttMapped = ppgtt.mapMemoryObject(kFbPpgttVa, memMgr, fbMemObjId, fbPageCount);
    }
    const uint64_t pml4Phys = ppgtt.pml4PhysAddr();

    // 1. Allocate 5 pages (20 KB):
    //   Page 0: Global HWSP (BCS0_RING_HWS_PGA)
    //   Page 1: Ring Buffer (4 KB)
    //   Page 2: Scratch / Fence page
    //   Page 3: LRCA Page 0 (PPHWSP, 4 KB)
    //   Page 4: LRCA Page 1 (Gen12 BCS0 Register State Context, 4 KB)
    uint32_t memId = 0;
    if (!memMgr.allocate(static_cast<uint64_t>(kTotalPages) * kGgttPageSize, kGgttPageSize,
                         MemoryUsage::CommandBuffer,
                         MemFlags::CpuVisible | MemFlags::GpuVisible,
                         memId)) {
        outResult.failureReason = "cmd_mem_alloc_failed";
        return false;
    }
    const GpuMemoryObject *obj = memMgr.getObject(memId);
    if (!obj || !obj->cpuVirtAddr) {
        memMgr.release(memId);
        outResult.failureReason = "cmd_mem_no_va";
        return false;
    }
    memset(obj->cpuVirtAddr, 0, static_cast<size_t>(obj->sizeBytes));

    // 2. Map all 5 pages into GGTT (Uncached PAT=0, Valid=1)
    for (uint32_t i = 0; i < kTotalPages; ++i) {
        const uint64_t phys = memMgr.getPagePhysAddr(memId, i);
        uint64_t pte = 0;
        if (phys == 0 ||
            !IntelXeGGTT::encodePte(phys, GgttCachePolicy::Uncached, true, pte) ||
            !ggttBackend.writePte(ggttBaseEntry + i, pte)) {
            for (uint32_t j = 0; j < i; ++j) {
                ggttBackend.writePte(ggttBaseEntry + j, 0ULL);
            }
            ggttBackend.flushTlb();
            memMgr.release(memId);
            outResult.failureReason = "ggtt_map_failed";
            return false;
        }
    }
    if (!ggttBackend.flushTlb()) {
        for (uint32_t i = 0; i < kTotalPages; ++i) {
            ggttBackend.writePte(ggttBaseEntry + i, 0ULL);
        }
        memMgr.release(memId);
        outResult.failureReason = "ggtt_tlb_flush_failed";
        return false;
    }

    const uint32_t hwspGgtt    = (ggttBaseEntry + 0U) << kGgttPageShift;
    const uint32_t ringGgtt    = (ggttBaseEntry + 1U) << kGgttPageShift;
    const uint32_t scratchGgtt = (ggttBaseEntry + 2U) << kGgttPageShift;
    const uint32_t lrcaGgtt    = (ggttBaseEntry + 3U) << kGgttPageShift;

    uint8_t *baseVa = static_cast<uint8_t *>(obj->cpuVirtAddr);
    uint32_t *ring     = reinterpret_cast<uint32_t *>(baseVa + 1U * kGgttPageSize);
    volatile uint32_t *scratch = reinterpret_cast<volatile uint32_t *>(baseVa + 2U * kGgttPageSize);
    uint32_t *lrcState = reinterpret_cast<uint32_t *>(baseVa + 4U * kGgttPageSize);

    // 3. Build BCS0 command stream in Ring Buffer (all lengths 8-byte aligned)
    uint32_t idx = 0;

    // 3a. MI_STORE_DATA_IMM (Gen12, Global GTT bit 22 = 1, 4 DWORDS: len = 2) -> scratch[0]
    ring[idx++] = 0x10400002U;
    ring[idx++] = scratchGgtt;
    ring[idx++] = 0U;
    ring[idx++] = kFenceMagic0;

    // 3b. 2D Blit via 48-bit PPGTT: XY_COLOR_BLT (solid orange 400x200 rect at center of 1920x1080 FB)
    if (outResult.ppgttMapped && fbStrideBytes >= 64U) {
        ring[idx++] = 0x54300005U; // XY_COLOR_BLT, 32bpp RGBA write, 7 DWORDS (len = 5)
        ring[idx++] = 0x03F00000U | (fbStrideBytes & 0xFFFFU);
        ring[idx++] = (440U << 16) | 760U;
        ring[idx++] = (640U << 16) | 1160U;
        ring[idx++] = static_cast<uint32_t>(kFbPpgttVa & 0xFFFFFFFFULL);
        ring[idx++] = static_cast<uint32_t>(kFbPpgttVa >> 32);
        ring[idx++] = 0x00FF8000U; // Bright Orange (XRGB8888)
        ring[idx++] = 0x00000000U; // MI_NOOP for 8-byte alignment
    }

    // 3c. MI_FLUSH_DW (Gen12: post-sync write Immediate Data to GGTT, 8-byte aligned) -> scratch[2]
    ring[idx++] = 0x13004002U;
    ring[idx++] = (scratchGgtt + 8U) | (1U << 2); // bit 2 = Global GTT, QWORD aligned (+8)
    ring[idx++] = 0U;
    ring[idx++] = kFenceMagic1;

    if ((idx & 1U) != 0U) {
        ring[idx++] = 0x00000000U; // MI_NOOP
    }
    const uint32_t tailBytes = idx * 4U;
    outResult.tailWritten = tailBytes;

    // 4. Populate Gen12 BCS0 Register State Context (LRCA Page 1)
    uint32_t c = 0;
    lrcState[c++] = 0x00000000U; // MI_NOOP
    lrcState[c++] = 0x1100101BU; // MI_LRI (14 pairs)
    lrcState[c++] = 0x22244U; lrcState[c++] = 0x00090009U; // CTX_CONTEXT_CONTROL
    lrcState[c++] = 0x22034U; lrcState[c++] = 0x00000000U; // RING_HEAD
    lrcState[c++] = 0x22030U; lrcState[c++] = tailBytes;   // RING_TAIL
    lrcState[c++] = 0x22038U; lrcState[c++] = ringGgtt;    // RING_BUFFER_START
    lrcState[c++] = 0x2203CU; lrcState[c++] = 0x00000001U; // RING_BUFFER_CTL (4 KB, Enable)
    lrcState[c++] = 0x22168U; lrcState[c++] = 0x00000000U; // RING_BBHEAD_UDW
    lrcState[c++] = 0x22140U; lrcState[c++] = 0x00000000U; // RING_BBHEAD
    lrcState[c++] = 0x22110U; lrcState[c++] = 0x00000010U; // RING_BBSTATE
    lrcState[c++] = 0x2211CU; lrcState[c++] = 0x00000000U; // RING_SBBHEAD_UDW
    lrcState[c++] = 0x22114U; lrcState[c++] = 0x00000000U; // RING_SBBHEAD
    lrcState[c++] = 0x22118U; lrcState[c++] = 0x00000000U; // RING_SBBSTATE
    lrcState[c++] = 0x221C0U; lrcState[c++] = 0x00000000U; // RING_BB_PER_CTX_PTR
    lrcState[c++] = 0x221C4U; lrcState[c++] = 0x00000000U; // RING_INDIRECT_CTX
    lrcState[c++] = 0x221C8U; lrcState[c++] = 0x00000000U; // RING_INDIRECT_CTX_OFFSET

    lrcState[c++] = 0x00000000U; // MI_NOOP
    lrcState[c++] = 0x00000000U; // MI_NOOP

    lrcState[c++] = 0x11001013U; // MI_LRI (10 pairs)
    lrcState[c++] = 0x223A8U; lrcState[c++] = 0x00000000U; // RING_CTX_TIMESTAMP
    lrcState[c++] = 0x2228CU; lrcState[c++] = 0x00000000U; // PDP3_UDW
    lrcState[c++] = 0x22288U; lrcState[c++] = 0x00000000U; // PDP3_LDW
    lrcState[c++] = 0x22284U; lrcState[c++] = 0x00000000U; // PDP2_UDW
    lrcState[c++] = 0x22280U; lrcState[c++] = 0x00000000U; // PDP2_LDW
    lrcState[c++] = 0x2227CU; lrcState[c++] = 0x00000000U; // PDP1_UDW
    lrcState[c++] = 0x22278U; lrcState[c++] = 0x00000000U; // PDP1_LDW
    lrcState[c++] = 0x22274U; lrcState[c++] = static_cast<uint32_t>(pml4Phys >> 32);
    lrcState[c++] = 0x22270U; lrcState[c++] = static_cast<uint32_t>(pml4Phys & 0xFFFFFFFFULL);
    lrcState[c++] = 0x22094U; lrcState[c++] = 0x00000000U; // RING_NOPID

    lrcState[c++] = 0x05000000U; // MI_BATCH_BUFFER_END

    memMgr.flushCpuCache(memId);

    // 5. Acquire GT Forcewake, enable Gen12 Execlists, and submit LRCA via ELSQ0 + EL_CR
    const bool fwOk = IntelXeGT::acquireForcewake(mmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
    if (!fwOk) {
        for (uint32_t i = 0; i < kTotalPages; ++i) {
            ggttBackend.writePte(ggttBaseEntry + i, 0ULL);
        }
        ggttBackend.flushTlb();
        memMgr.release(memId);
        outResult.failureReason = "forcewake_gt_failed";
        return false;
    }

    (void)mmio.read32(Regs::kBcs0RingHead, outResult.headBefore);
    (void)mmio.write32(Regs::kBcs0RingHwsPga, hwspGgtt);
    (void)mmio.write32(Regs::kBcs0RingModeGen7, Regs::kRingModeRunListSet);

    const uint32_t descLo = (lrcaGgtt & 0xFFFFF000U) | 0x00000139U;
    const uint32_t descHi = 0x00000001U;

    const bool wLo = mmio.write32(Regs::kBcs0ExeclistSq0Lo, descLo);
    const bool wHi = mmio.write32(Regs::kBcs0ExeclistSq0Hi, descHi);
    const bool wCr = mmio.write32(Regs::kBcs0ExeclistCtrl, 0x00000001U);
    outResult.submitted = (wLo && wHi && wCr);

    // 6. Poll for both fences (scratch[0] == kFenceMagic0, scratch[2] == kFenceMagic1)
    for (uint32_t i = 0; i < kPollTries; ++i) {
        invalidateCacheLine(scratch);
        const uint32_t s0 = scratch[0];
        const uint32_t s2 = scratch[2];
        uint32_t head = 0;
        (void)mmio.read32(Regs::kBcs0RingHead, head);
        outResult.scratch0  = s0;
        outResult.scratch1  = s2;
        outResult.headAfter = head;
        if (s0 == kFenceMagic0 && s2 == kFenceMagic1) {
            outResult.fenceOk = true;
            break;
        }
#ifdef KERNEL
        IODelay(100);
#endif
    }

    (void)mmio.read32(Regs::kBcs0RingActhd, outResult.bcsActhd);
    (void)mmio.read32(Regs::kBcs0RingCtl, outResult.bcsCtlAfter);
    (void)mmio.read32(Regs::kBcs0RingMiMode, outResult.bcsMiModeAfter);
    (void)mmio.read32(Regs::kBcs0RingModeGen7, outResult.ringModeAfter);
    (void)mmio.read32(Regs::kBcs0ExeclistStatusLo, outResult.execlistStatLo);
    (void)mmio.read32(Regs::kBcs0ExeclistStatusHi, outResult.execlistStatHi);
    outResult.headAdvanced = ((outResult.headAfter & 0x001FFFFCU) == tailBytes);

    // Read back center pixel (x=960, y=540) from FB RAM to confirm GPU 2D Blit wrote 0x00FF8000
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

    (void)IntelXeGT::releaseForcewake(mmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);

    if (outResult.fenceOk || ((outResult.bcsMiModeAfter & Regs::kRingMiModeIdleBit) != 0U)) {
        for (uint32_t i = 0; i < kTotalPages; ++i) {
            ggttBackend.writePte(ggttBaseEntry + i, 0ULL);
        }
        ggttBackend.flushTlb();
        memMgr.release(memId);
    }

    if (!outResult.fenceOk) {
        outResult.failureReason = outResult.headAdvanced ? "head_ok_fence_mismatch" : "execlist_timeout";
    }
    return outResult.fenceOk;
}

} // namespace IntelXe
