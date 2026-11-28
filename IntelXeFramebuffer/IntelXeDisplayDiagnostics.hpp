#pragma once

#include <stdint.h>
#include "IntelXePowerWell.hpp"
#include "IntelXePPS.hpp"

namespace IntelXe {

class IntelXeMMIO;

struct CdclkSnapshot {
    uint32_t   rawCdclkCtl    = 0;
    uint16_t   freqDecimal    = 0; // CDCLK_CTL[10:0]
    uint8_t    cd2xDivSel     = 0; // CDCLK_CTL[23:22]: 0=/1, 1=/1.5, 2=/2, 3=/4
    bool       mdclkSourcePll = false; // CDCLK_CTL[19]
    uint32_t   freqKhz        = 0; // Non-zero only for confirmed Tiger Lake configurations
    DiagStatus status         = DiagStatus::Unavailable;
};

struct DdiBufferSnapshot {
    uint32_t   rawDdiBufCtlA = 0;
    bool       bufferEnabled = false;
    DiagStatus status        = DiagStatus::Unavailable;
};

struct PhySnapshot {
    DiagStatus status = DiagStatus::Unavailable; // Combo PHY not yet audited
};

struct PsrSnapshot {
    uint32_t   rawPsr1Ctl   = 0;
    uint32_t   rawPsr2Ctl   = 0;
    bool       psr1Enabled  = false;
    bool       psr2Enabled  = false;
    DiagStatus status       = DiagStatus::Unavailable;
};

struct DcStateSnapshot {
    uint32_t   rawDcStateEn = 0;
    bool       dc5Allowed   = false;
    bool       dc6Allowed   = false;
    DiagStatus status       = DiagStatus::Unavailable;
};

struct DisplayHardwareSnapshot {
    PowerWellDomainState auxPowerWell {};
    PowerWellDomainState ddiPowerWell {};
    PpsSnapshot          pps {};
    CdclkSnapshot        cdclk {};
    DdiBufferSnapshot    ddiBufferState {};
    PhySnapshot          phyState {};
    PsrSnapshot          psrState {};
    DcStateSnapshot      dcState {};
    DiagStatus           snapshotIntegrity = DiagStatus::Unavailable;
};

class IntelXeDisplayDiagnostics {
public:
    static CdclkSnapshot decodeCdclk(bool ok, uint32_t rawCdclkCtl);
#ifdef KERNEL
    static DisplayHardwareSnapshot capture(const IntelXeMMIO &mmio);
#endif
    static void evaluateIntegrity(DisplayHardwareSnapshot &snap);
    static void logSnapshot(const DisplayHardwareSnapshot &snap);
};

} // namespace IntelXe
