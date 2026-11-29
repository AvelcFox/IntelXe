#include "IntelXeGT.hpp"
#include "IntelXeRegisters.hpp"

#ifdef KERNEL
#include <IOKit/IOLib.h>
#endif

namespace IntelXe {

bool IntelXeGT::acquireForcewake(IMmioAccessor &mmio, uint32_t reqReg, uint32_t ackReg) {
    if (!mmio.isWritable()) {
        return false;
    }
    if (!mmio.write32(reqReg, Regs::kForcewakeKernelSet)) {
        return false;
    }
    for (uint32_t i = 0; i < kForcewakePollTries; ++i) {
        uint32_t ack = 0;
        if (mmio.read32(ackReg, ack) && ((ack & Regs::kForcewakeKernelBit) != 0U)) {
            return true;
        }
#ifdef KERNEL
        IODelay(100);
#endif
    }
    return false;
}

bool IntelXeGT::releaseForcewake(IMmioAccessor &mmio, uint32_t reqReg, uint32_t ackReg) {
    if (!mmio.isWritable()) {
        return false;
    }
    if (!mmio.write32(reqReg, Regs::kForcewakeKernelClear)) {
        return false;
    }
    for (uint32_t i = 0; i < kForcewakePollTries; ++i) {
        uint32_t ack = 0;
        if (mmio.read32(ackReg, ack) && ((ack & Regs::kForcewakeKernelBit) == 0U)) {
            return true;
        }
#ifdef KERNEL
        IODelay(100);
#endif
    }
    return false;
}

bool IntelXeGT::probeGt(IMmioAccessor &mmio, GtDiscoveryInfo &outInfo) {
    outInfo = {};
    if (!mmio.isWritable()) {
        return false;
    }

    outInfo.forcewakeGtOk     = acquireForcewake(mmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
    outInfo.forcewakeRenderOk = acquireForcewake(mmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);

    if (outInfo.forcewakeGtOk || outInfo.forcewakeRenderOk) {
        (void)mmio.read32(Regs::kGen12MirrorFuse3, outInfo.mirrorFuse3);
        (void)mmio.read32(Regs::kGen6GtCoreStatus, outInfo.gtCoreStatus);

        const bool rcsT1 = mmio.read32(Regs::kRcs0RingTimestamp, outInfo.rcsTimestamp1);
        const bool bcsT1 = mmio.read32(Regs::kBcs0RingTimestamp, outInfo.bcsTimestamp1);
#ifdef KERNEL
        IODelay(500); // 0.5 ms to confirm GPU clock ticks
#endif
        const bool rcsT2 = mmio.read32(Regs::kRcs0RingTimestamp, outInfo.rcsTimestamp2);
        const bool bcsT2 = mmio.read32(Regs::kBcs0RingTimestamp, outInfo.bcsTimestamp2);

        if (rcsT1 && rcsT2) {
            outInfo.rcsTimestampDelta = outInfo.rcsTimestamp2 - outInfo.rcsTimestamp1;
            outInfo.rcsClockTicking   = (outInfo.rcsTimestampDelta != 0U);
        }
        if (bcsT1 && bcsT2) {
            outInfo.bcsTimestampDelta = outInfo.bcsTimestamp2 - outInfo.bcsTimestamp1;
            outInfo.bcsClockTicking   = (outInfo.bcsTimestampDelta != 0U);
        }

        if (mmio.read32(Regs::kRcs0RingMiMode, outInfo.rcsMiMode)) {
            outInfo.rcsIdle = ((outInfo.rcsMiMode & Regs::kRingMiModeIdleBit) != 0U);
        }
        (void)mmio.read32(Regs::kRcs0RingModeGen7, outInfo.rcsRingMode);

        if (mmio.read32(Regs::kBcs0RingMiMode, outInfo.bcsMiMode)) {
            outInfo.bcsIdle = ((outInfo.bcsMiMode & Regs::kRingMiModeIdleBit) != 0U);
        }
        if (mmio.read32(Regs::kBcs0RingModeGen7, outInfo.bcsRingMode)) {
            outInfo.bcsExeclistsMode = ((outInfo.bcsRingMode & Regs::kRingModeRunListEnable) != 0U);
        }
        (void)mmio.read32(Regs::kBcs0RingHead, outInfo.bcsRingHead);
        (void)mmio.read32(Regs::kBcs0RingTail, outInfo.bcsRingTail);
        (void)mmio.read32(Regs::kBcs0RingCtl, outInfo.bcsRingCtl);
    }

    if (outInfo.forcewakeRenderOk) {
        (void)releaseForcewake(mmio, Regs::kForcewakeRenderGen9, Regs::kForcewakeAckRenderGen9);
    }
    if (outInfo.forcewakeGtOk) {
        (void)releaseForcewake(mmio, Regs::kForcewakeGtGen9, Regs::kForcewakeAckGtGen9);
    }

    return outInfo.forcewakeGtOk || outInfo.forcewakeRenderOk;
}

} // namespace IntelXe
