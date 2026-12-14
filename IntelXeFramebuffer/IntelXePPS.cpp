#include "IntelXePPS.hpp"
#include "IntelXeRegisters.hpp"
#ifdef KERNEL
#include "IntelXeMMIO.hpp"
#include <IOKit/IOLib.h>
#endif

namespace IntelXe {

PpsSeqState IntelXePPS::decodeSeqState(uint8_t rawState) {
    switch (rawState & 0x0FU) {
        case 0x0: return PpsSeqState::OffIdle;
        case 0x1: return PpsSeqState::OffS0_1;
        case 0x2: return PpsSeqState::OffS0_2;
        case 0x3: return PpsSeqState::OffS0_3;
        case 0x8: return PpsSeqState::OnIdle;
        case 0x9: return PpsSeqState::OnS1_0;
        case 0xA: return PpsSeqState::OnS1_2;
        case 0xB: return PpsSeqState::OnS1_3;
        case 0xF: return PpsSeqState::Reset;
        default:  return PpsSeqState::UnknownReserved;
    }
}

PpsSnapshot IntelXePPS::decode(bool statusOk, uint32_t ppStatus,
                               bool controlOk, uint32_t ppControl) {
    PpsSnapshot out {};
    if (!statusOk && !controlOk) {
        out.panelStatus        = DiagStatus::Unavailable;
        out.vddHeuristicStatus = DiagStatus::Unavailable;
        return out;
    }

    if (statusOk) {
        out.rawPpStatus      = ppStatus;
        out.panelPowerOn     = (ppStatus & Regs::kPpOn) != 0U;
        out.panelReady       = (ppStatus & Regs::kPpReady) != 0U;
        out.sequence         = static_cast<PpsSequence>(
            (ppStatus & Regs::kPpSequenceMask) >> Regs::kPpSequenceShift);
        out.cycleDelayActive = (ppStatus & Regs::kPpCycleDelayActive) != 0U;
        out.rawSeqState      = static_cast<uint8_t>(ppStatus & Regs::kPpSequenceStateMask);
        out.seqState         = decodeSeqState(out.rawSeqState);

        if (out.seqState == PpsSeqState::UnknownReserved) {
            out.panelStatus = DiagStatus::Suspicious;
        } else if (out.sequence != PpsSequence::None) {
            out.panelStatus = DiagStatus::Pending;
        } else if (out.panelPowerOn && !out.panelReady) {
            out.panelStatus = DiagStatus::Suspicious;
        } else {
            out.panelStatus = DiagStatus::Valid;
        }
    }

    if (controlOk) {
        out.rawPpControl     = ppControl;
        out.ctrlPanelPowerOn = (ppControl & Regs::kPpPanelPowerOn) != 0U;
        out.ctrlForceVdd     = (ppControl & Regs::kEdpForceVdd) != 0U;
    }

    // Heuristic only: PP_CONTROL bits are requests, not physical VDD telemetry.
    if (statusOk && controlOk) {
        out.vddRequestedOrPanelOn = out.panelPowerOn || out.ctrlForceVdd;
        out.vddHeuristicStatus    = DiagStatus::Valid;
    } else if (statusOk) {
        out.vddRequestedOrPanelOn = out.panelPowerOn;
        out.vddHeuristicStatus    = DiagStatus::Suspicious;
    } else {
        out.vddRequestedOrPanelOn = out.ctrlForceVdd;
        out.vddHeuristicStatus    = DiagStatus::Suspicious;
    }

    return out;
}

#ifdef KERNEL
PpsSnapshot IntelXePPS::read(const IntelXeMMIO &mmio) {
    uint32_t st  = 0;
    uint32_t ctl = 0;
    const bool stOk  = mmio.read32(Regs::kPchPpStatus, st);
    const bool ctlOk = mmio.read32(Regs::kPchPpControl, ctl);
    return decode(stOk, st, ctlOk, ctl);
}

bool IntelXePPS::ensurePanelPowerOn(IntelXeMMIO &mmio) {
    if (!mmio.isWritable()) {
        return false;
    }
    uint32_t st = 0;
    if (!mmio.read32(Regs::kPchPpStatus, st)) {
        return false;
    }
    if ((st & (Regs::kPpOn | Regs::kPpReady)) == (Regs::kPpOn | Regs::kPpReady)) {
        return true;
    }

    // Respect panel cycle delay before requesting power up.
    for (uint32_t i = 0; i < 100U && (st & Regs::kPpCycleDelayActive) != 0U; ++i) {
        IOSleep(5);
        if (!mmio.read32(Regs::kPchPpStatus, st)) {
            return false;
        }
    }

    uint32_t ctl = 0;
    if (!mmio.read32(Regs::kPchPpControl, ctl)) {
        return false;
    }
    const uint32_t req = (ctl & 0xFFFFU) | Regs::kPpControlUnlockKey |
                         Regs::kPpPanelPowerOn | Regs::kEdpForceVdd;
    if (!mmio.write32(Regs::kPchPpControl, req)) {
        return false;
    }

    for (uint32_t i = 0; i < 100U; ++i) {
        IOSleep(5);
        if (!mmio.read32(Regs::kPchPpStatus, st)) {
            return false;
        }
        if ((st & (Regs::kPpOn | Regs::kPpReady)) == (Regs::kPpOn | Regs::kPpReady)) {
            return true;
        }
    }
    return false;
}
#endif

} // namespace IntelXe
