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

bool IntelXeCommandSubmit::runBcsSmokeTest(IMmioAccessor &mmio,
                                           IGgttBackend &ggttBackend,
                                           IntelXeMemoryManager &memMgr,
                                           uint32_t ggttBaseEntry,
                                           uint64_t fbGgttOffset,
                                           uint32_t fbStrideBytes,
                                           BcsSubmitResult &outResult) {
    outResult = {};
    if (!mmio.isWritable() || !ggttBackend.isWritable() || !memMgr.isInitialized()) {
        outResult.failureReason = "hw_or_mem_not_ready";
        return false;
    }
    if (ggttBaseEntry < 0x1000U || (ggttBaseEntry + 3U) > 0x10000U) {
        outResult.failureReason = "invalid_ggtt_base";
        return false;
    }

    // 1. Allocate 3 pages (12 KB): page 0 = HWSP, page 1 = Ring Buffer, page 2 = Scratch/Fence
    uint32_t memId = 0;
    if (!memMgr.allocate(3ULL * kGgttPageSize, kGgttPageSize,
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

    // 2. Map the 3 pages into GGTT (Uncached PAT=0, Valid=1)
    for (uint32_t i = 0; i < 3U; ++i) {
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
        for (uint32_t i = 0; i < 3U; ++i) {
            ggttBackend.writePte(ggttBaseEntry + i, 0ULL);
        }
        memMgr.release(memId);
        outResult.failureReason = "ggtt_tlb_flush_failed";
        return false;
    }

    const uint32_t hwspGgtt    = (ggttBaseEntry + 0U) << kGgttPageShift;
    const uint32_t ringGgtt    = (ggttBaseEntry + 1U) << kGgttPageShift;
    const uint32_t scratchGgtt = (ggttBaseEntry + 2U) << kGgttPageShift;

    uint8_t *baseVa = static_cast<uint8_t *>(obj->cpuVirtAddr);
    uint32_t *ring  = reinterpret_cast<uint32_t *>(baseVa + kGgttPageSize);
    volatile uint32_t *scratch = reinterpret_cast<volatile uint32_t *>(baseVa + 2U * kGgttPageSize);

    // 3. Build BCS0 command stream (all lengths 8-byte aligned)
    uint32_t idx = 0;

    // 3a. MI_STORE_DATA_IMM (Gen12, Global GTT bit 22 = 1, 4 DWORDS: len = 2)
    ring[idx++] = 0x10400002U; // (0x20 << 23) | (1 << 22) | 2
    ring[idx++] = scratchGgtt;
    ring[idx++] = 0U;
    ring[idx++] = kFenceMagic0;

    // 3b. Optional 2D Blit: XY_COLOR_BLT (solid orange 400x200 rect at center of 1920x1080 FB)
    if (fbGgttOffset != 0 && fbGgttOffset <= 0xFFFFFFFFULL && fbStrideBytes >= 64U) {
        // Gen8-Gen12 XY_COLOR_BLT: 7 DWORDS (len = 5), 32bpp RGBA write
        ring[idx++] = 0x54300005U; // (2 << 29) | (0x50 << 22) | (3 << 20) | 5
        ring[idx++] = 0x03F00000U | (fbStrideBytes & 0xFFFFU); // 32bpp | ROP 0xF0 (PATCOPY) | pitch
        ring[idx++] = (440U << 16) | 760U;  // (y1 << 16) | x1
        ring[idx++] = (640U << 16) | 1160U; // (y2 << 16) | x2
        ring[idx++] = static_cast<uint32_t>(fbGgttOffset);
        ring[idx++] = 0U;
        ring[idx++] = 0x00FF8000U; // Bright Orange (XRGB8888)
        ring[idx++] = 0x00000000U; // MI_NOOP for 8-byte alignment
    }

    // 3c. MI_FLUSH_DW (Gen12: post-sync write Immediate Data to GGTT, 4 DWORDS: len = 2)
    // Opcode 0x26 << 23 = 0x13000000; bit 14 = Post-Sync Write Imm (0x4000); bit 2 of addr = GGTT
    ring[idx++] = 0x13004002U;
    ring[idx++] = (scratchGgtt + 4U) | (1U << 2); // bit 2 = Global GTT
    ring[idx++] = 0U;
    ring[idx++] = kFenceMagic1;

    if ((idx & 1U) != 0U) {
        ring[idx++] = 0x00000000U; // MI_NOOP
    }
    const uint32_t tailBytes = idx * 4U;
    outResult.tailWritten = tailBytes;

    // Flush CPU cache so GPU sees all ring commands and zeroed scratch page in DRAM
    memMgr.flushCpuCache(memId);

    // 4. Acquire GT Forcewake and submit to BCS0 legacy ring
    const bool fwOk = IntelXeGT::acquireForcewake(mmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
    if (!fwOk) {
        for (uint32_t i = 0; i < 3U; ++i) {
            ggttBackend.writePte(ggttBaseEntry + i, 0ULL);
        }
        ggttBackend.flushTlb();
        memMgr.release(memId);
        outResult.failureReason = "forcewake_gt_failed";
        return false;
    }

    (void)mmio.read32(Regs::kBcs0RingHead, outResult.headBefore);

    // Stop ring, set HWSP/HEAD/TAIL/START, enable 4 KB ring, write TAIL to kick GPU
    (void)mmio.write32(Regs::kBcs0RingCtl, 0U);
    (void)mmio.write32(Regs::kBcs0RingHwsPga, hwspGgtt);
    (void)mmio.write32(Regs::kBcs0RingHead, 0U);
    (void)mmio.write32(Regs::kBcs0RingTail, 0U);
    (void)mmio.write32(Regs::kBcs0RingStart, ringGgtt);
    (void)mmio.write32(Regs::kBcs0RingCtl, 0x00000001U); // 4 KB ring (0 << 12) | Enable
    outResult.submitted = mmio.write32(Regs::kBcs0RingTail, tailBytes);

    // 5. Poll for fence completion and RING_HEAD advancement
    for (uint32_t i = 0; i < kPollTries; ++i) {
        invalidateCacheLine(scratch);
        const uint32_t s0 = scratch[0];
        const uint32_t s1 = scratch[1];
        uint32_t head = 0;
        (void)mmio.read32(Regs::kBcs0RingHead, head);
        outResult.scratch0  = s0;
        outResult.scratch1  = s1;
        outResult.headAfter = head;
        if (s0 == kFenceMagic0 && s1 == kFenceMagic1) {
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
    outResult.headAdvanced = ((outResult.headAfter & 0x001FFFFCU) == tailBytes);

    // 6. Stop BCS0 ring cleanly and release Forcewake
    (void)mmio.write32(Regs::kBcs0RingCtl, 0U);
    (void)IntelXeGT::releaseForcewake(mmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);

    // Clean up GGTT PTEs and memory only if engine stopped/idle (safe lifetime protection)
    if (outResult.fenceOk || ((outResult.bcsMiModeAfter & Regs::kRingMiModeIdleBit) != 0U)) {
        for (uint32_t i = 0; i < 3U; ++i) {
            ggttBackend.writePte(ggttBaseEntry + i, 0ULL);
        }
        ggttBackend.flushTlb();
        memMgr.release(memId);
    }

    if (!outResult.fenceOk) {
        outResult.failureReason = outResult.headAdvanced ? "head_ok_fence_mismatch" : "ring_timeout";
    }
    return outResult.fenceOk;
}

} // namespace IntelXe
