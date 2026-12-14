#pragma once

#include <stdint.h>
#include "IntelXePowerWell.hpp"

namespace IntelXe {

class IntelXeMMIO;

// PP_STATUS[29:28] PP_SEQUENCE
enum class PpsSequence : uint8_t {
    None       = 0,
    PowerUp    = 1,
    PowerDown  = 2,
    PowerCycle = 3
};

// PP_STATUS[3:0] PP_SEQUENCE_STATE (intel_pps_regs.h)
enum class PpsSeqState : uint8_t {
    OffIdle         = 0x0,
    OffS0_1         = 0x1,
    OffS0_2         = 0x2,
    OffS0_3         = 0x3,
    OnIdle          = 0x8,
    OnS1_0          = 0x9,
    OnS1_2          = 0xA,
    OnS1_3          = 0xB,
    Reset           = 0xF,
    UnknownReserved = 0xFF
};

struct PpsSnapshot {
    uint32_t    rawPpStatus            = 0;
    uint32_t    rawPpControl           = 0;
    bool        panelPowerOn           = false; // PP_STATUS[31] PP_ON
    bool        panelReady             = false; // PP_STATUS[30] PP_READY
    PpsSequence sequence               = PpsSequence::None; // PP_STATUS[29:28]
    bool        cycleDelayActive       = false; // PP_STATUS[27]
    uint8_t     rawSeqState            = 0;     // PP_STATUS[3:0]
    PpsSeqState seqState               = PpsSeqState::OffIdle;
    bool        ctrlPanelPowerOn       = false; // PP_CONTROL[0] (control bit, not physical state)
    bool        ctrlForceVdd           = false; // PP_CONTROL[3] (control bit, not physical state)
    bool        vddRequestedOrPanelOn  = false; // Heuristic: PP_ON || EDP_FORCE_VDD
    DiagStatus  panelStatus            = DiagStatus::Unavailable;
    DiagStatus  vddHeuristicStatus     = DiagStatus::Unavailable;
};

class IntelXePPS {
public:
    static PpsSeqState decodeSeqState(uint8_t rawState);
    static PpsSnapshot decode(bool statusOk, uint32_t ppStatus,
                              bool controlOk, uint32_t ppControl);
#ifdef KERNEL
    static PpsSnapshot read(const IntelXeMMIO &mmio);
    static bool ensurePanelPowerOn(IntelXeMMIO &mmio);
#endif
};

} // namespace IntelXe
