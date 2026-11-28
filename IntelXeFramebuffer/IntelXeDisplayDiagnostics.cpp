#include "IntelXeDisplayDiagnostics.hpp"
#include "IntelXeRegisters.hpp"
#ifdef KERNEL
#include "IntelXeMMIO.hpp"
#include <IOKit/IOLib.h>
#define XE_DIAG_LOG(fmt, ...) IOLog("[IntelXe] " fmt "\n", ##__VA_ARGS__)
#else
#include <cstdio>
#define XE_DIAG_LOG(fmt, ...) std::printf("[IntelXe] " fmt "\n", ##__VA_ARGS__)
#endif

namespace IntelXe {

namespace {

const char *diagStatusStr(DiagStatus s) {
    switch (s) {
        case DiagStatus::Valid:        return "Valid";
        case DiagStatus::Unavailable:  return "Unavailable";
        case DiagStatus::Pending:      return "Pending";
        case DiagStatus::Suspicious:   return "Suspicious";
        case DiagStatus::Inconsistent: return "Inconsistent";
    }
    return "Unknown";
}

// Confirmed Tiger Lake CDCLK frequencies (intel_cdclk.c tgl_cdclk_table + bypass refclks)
// decimal = (freq_MHz * 2) - 1, i.e. freqKhz = (decimal + 1) * 500 (approx for .2/.4/.8 MHz)
struct TglCdclkEntry {
    uint16_t decimal;
    uint32_t freqKhz;
};

constexpr TglCdclkEntry kTglConfirmedCdclk[] = {
    { 37,   19200  }, // 19.2 MHz bypass
    { 47,   24000  }, // 24.0 MHz bypass
    { 75,   38400  }, // 38.4 MHz bypass
    { 344,  172800 }, // 172.8 MHz
    { 359,  180000 }, // 180.0 MHz
    { 383,  192000 }, // 192.0 MHz
    { 613,  307200 }, // 307.2 MHz
    { 623,  312000 }, // 312.0 MHz
    { 647,  324000 }, // 324.0 MHz
    { 651,  326400 }, // 326.4 MHz
    { 652,  326400 }, // 326.4 MHz (rounded)
    { 959,  480000 }, // 480.0 MHz
    { 1103, 552000 }, // 552.0 MHz
    { 1112, 556800 }, // 556.8 MHz
    { 1295, 648000 }, // 648.0 MHz
    { 1304, 652800 }  // 652.8 MHz
};

} // namespace

CdclkSnapshot IntelXeDisplayDiagnostics::decodeCdclk(bool ok, uint32_t rawCdclkCtl) {
    CdclkSnapshot out {};
    if (!ok) {
        out.status = DiagStatus::Unavailable;
        return out;
    }

    out.rawCdclkCtl    = rawCdclkCtl;
    out.freqDecimal    = static_cast<uint16_t>(rawCdclkCtl & Regs::kCdclkFreqDecimalMask);
    out.cd2xDivSel     = static_cast<uint8_t>(
        (rawCdclkCtl & Regs::kCdclkCd2xDivMask) >> Regs::kCdclkCd2xDivShift);
    out.mdclkSourcePll = (rawCdclkCtl & Regs::kCdclkMdclkSrcSel) != 0U;

    if (rawCdclkCtl == 0 || out.freqDecimal == 0) {
        out.freqKhz = 0;
        out.status  = DiagStatus::Suspicious;
        return out;
    }

    for (const auto &entry : kTglConfirmedCdclk) {
        if (entry.decimal == out.freqDecimal) {
            out.freqKhz = entry.freqKhz;
            out.status  = DiagStatus::Valid;
            return out;
        }
    }

    // Do not invent a frequency for unconfirmed decimal/divider combinations
    out.freqKhz = 0;
    out.status  = DiagStatus::Suspicious;
    return out;
}

#ifdef KERNEL
DisplayHardwareSnapshot IntelXeDisplayDiagnostics::capture(const IntelXeMMIO &mmio) {
    DisplayHardwareSnapshot snap {};

    snap.auxPowerWell = IntelXePowerWell::readAuxA(mmio);
    snap.ddiPowerWell = IntelXePowerWell::readDdiA(mmio);
    snap.pps          = IntelXePPS::read(mmio);

    uint32_t cdclkRaw = 0;
    const bool cdclkOk = mmio.read32(Regs::kCdclkCtl, cdclkRaw);
    snap.cdclk = decodeCdclk(cdclkOk, cdclkRaw);

    uint32_t ddiBufRaw = 0;
    if (mmio.read32(Regs::kDdiBufCtlA, ddiBufRaw)) {
        snap.ddiBufferState.rawDdiBufCtlA = ddiBufRaw;
        snap.ddiBufferState.bufferEnabled = (ddiBufRaw & Regs::kDdiBufCtlEnable) != 0U;
        snap.ddiBufferState.status        = DiagStatus::Valid;
    }

    snap.phyState.status = DiagStatus::Unavailable;

    uint32_t psr1Raw = 0;
    uint32_t psr2Raw = 0;
    const bool psr1Ok = mmio.read32(Regs::kEdpPsrCtlA, psr1Raw);
    const bool psr2Ok = mmio.read32(Regs::kEdpPsr2CtlA, psr2Raw);
    if (psr1Ok && psr2Ok) {
        snap.psrState.rawPsr1Ctl  = psr1Raw;
        snap.psrState.rawPsr2Ctl  = psr2Raw;
        snap.psrState.psr1Enabled = (psr1Raw & Regs::kEdpPsrEnable) != 0U;
        snap.psrState.psr2Enabled = (psr2Raw & Regs::kEdpPsrEnable) != 0U;
        snap.psrState.status      = (snap.psrState.psr1Enabled && snap.psrState.psr2Enabled)
                                    ? DiagStatus::Inconsistent
                                    : DiagStatus::Valid;
    }

    uint32_t dcRaw = 0;
    if (mmio.read32(Regs::kDcStateEn, dcRaw)) {
        snap.dcState.rawDcStateEn = dcRaw;
        snap.dcState.dc5Allowed   = (dcRaw & Regs::kDcStateEnUpToDc5) != 0U;
        snap.dcState.dc6Allowed   = (dcRaw & Regs::kDcStateEnUpToDc6) != 0U;
        snap.dcState.status       = DiagStatus::Valid;
    }

    evaluateIntegrity(snap);
    return snap;
}
#endif

void IntelXeDisplayDiagnostics::evaluateIntegrity(DisplayHardwareSnapshot &snap) {
    const bool anyInconsistent =
        (snap.auxPowerWell.status     == DiagStatus::Inconsistent) ||
        (snap.ddiPowerWell.status     == DiagStatus::Inconsistent) ||
        (snap.pps.panelStatus         == DiagStatus::Inconsistent) ||
        (snap.pps.vddHeuristicStatus  == DiagStatus::Inconsistent) ||
        (snap.psrState.status         == DiagStatus::Inconsistent);

    const bool coreUnavailable =
        (snap.auxPowerWell.status     == DiagStatus::Unavailable) ||
        (snap.ddiPowerWell.status     == DiagStatus::Unavailable) ||
        (snap.pps.panelStatus         == DiagStatus::Unavailable) ||
        (snap.cdclk.status            == DiagStatus::Unavailable) ||
        (snap.ddiBufferState.status   == DiagStatus::Unavailable);

    const bool anySuspicious =
        (snap.auxPowerWell.status     == DiagStatus::Suspicious) ||
        (snap.ddiPowerWell.status     == DiagStatus::Suspicious) ||
        (snap.pps.panelStatus         == DiagStatus::Suspicious) ||
        (snap.pps.vddHeuristicStatus  == DiagStatus::Suspicious) ||
        (snap.cdclk.status            == DiagStatus::Suspicious);

    const bool anyPending =
        (snap.auxPowerWell.status     == DiagStatus::Pending) ||
        (snap.ddiPowerWell.status     == DiagStatus::Pending) ||
        (snap.pps.panelStatus         == DiagStatus::Pending);

    if (anyInconsistent) {
        snap.snapshotIntegrity = DiagStatus::Inconsistent;
    } else if (coreUnavailable) {
        snap.snapshotIntegrity = DiagStatus::Unavailable;
    } else if (anySuspicious) {
        snap.snapshotIntegrity = DiagStatus::Suspicious;
    } else if (anyPending) {
        snap.snapshotIntegrity = DiagStatus::Pending;
    } else {
        snap.snapshotIntegrity = DiagStatus::Valid;
    }
}

void IntelXeDisplayDiagnostics::logSnapshot(const DisplayHardwareSnapshot &snap) {
    XE_DIAG_LOG("Display Hardware Snapshot");

    XE_DIAG_LOG("AUX_A Power Well (%s):", diagStatusStr(snap.auxPowerWell.status));
    if (snap.auxPowerWell.status != DiagStatus::Unavailable) {
        XE_DIAG_LOG("  BIOS Request: %d  BIOS State: %d (raw=0x%08x)",
                    snap.auxPowerWell.biosRequest ? 1 : 0,
                    snap.auxPowerWell.biosState ? 1 : 0,
                    snap.auxPowerWell.rawBiosReg);
        XE_DIAG_LOG("  Driver Request: %d  Driver State: %d (raw=0x%08x)",
                    snap.auxPowerWell.driverRequest ? 1 : 0,
                    snap.auxPowerWell.driverState ? 1 : 0,
                    snap.auxPowerWell.rawDriverReg);
    } else {
        XE_DIAG_LOG("  Unavailable");
    }

    XE_DIAG_LOG("DDI_A Power Well (%s):", diagStatusStr(snap.ddiPowerWell.status));
    if (snap.ddiPowerWell.status != DiagStatus::Unavailable) {
        XE_DIAG_LOG("  BIOS Request: %d  BIOS State: %d (raw=0x%08x)",
                    snap.ddiPowerWell.biosRequest ? 1 : 0,
                    snap.ddiPowerWell.biosState ? 1 : 0,
                    snap.ddiPowerWell.rawBiosReg);
        XE_DIAG_LOG("  Driver Request: %d  Driver State: %d (raw=0x%08x)",
                    snap.ddiPowerWell.driverRequest ? 1 : 0,
                    snap.ddiPowerWell.driverState ? 1 : 0,
                    snap.ddiPowerWell.rawDriverReg);
    } else {
        XE_DIAG_LOG("  Unavailable");
    }

    XE_DIAG_LOG("Panel Power (panel=%s, vdd_heuristic=%s):",
                diagStatusStr(snap.pps.panelStatus), diagStatusStr(snap.pps.vddHeuristicStatus));
    XE_DIAG_LOG("  PP_ON=%d PP_READY=%d Seq=%u SeqState=0x%x | Ctrl(PanelOn=%d ForceVDD=%d) HeuristicVDD=%d",
                snap.pps.panelPowerOn ? 1 : 0,
                snap.pps.panelReady ? 1 : 0,
                static_cast<unsigned>(snap.pps.sequence),
                snap.pps.rawSeqState,
                snap.pps.ctrlPanelPowerOn ? 1 : 0,
                snap.pps.ctrlForceVdd ? 1 : 0,
                snap.pps.vddRequestedOrPanelOn ? 1 : 0);

    XE_DIAG_LOG("CDCLK (%s): Frequency=%u kHz (dec=%u div2x=%u mdclkPll=%d raw=0x%08x)",
                diagStatusStr(snap.cdclk.status),
                snap.cdclk.freqKhz, snap.cdclk.freqDecimal,
                snap.cdclk.cd2xDivSel, snap.cdclk.mdclkSourcePll ? 1 : 0,
                snap.cdclk.rawCdclkCtl);

    XE_DIAG_LOG("DDI_A (%s): Buffer Enabled=%d (raw=0x%08x), PHY State=%s",
                diagStatusStr(snap.ddiBufferState.status),
                snap.ddiBufferState.bufferEnabled ? 1 : 0,
                snap.ddiBufferState.rawDdiBufCtlA,
                diagStatusStr(snap.phyState.status));

    XE_DIAG_LOG("PSR (%s): PSR1=%d PSR2=%d",
                diagStatusStr(snap.psrState.status),
                snap.psrState.psr1Enabled ? 1 : 0,
                snap.psrState.psr2Enabled ? 1 : 0);

    XE_DIAG_LOG("DC State (%s): DC5=%d DC6=%d (raw=0x%08x)",
                diagStatusStr(snap.dcState.status),
                snap.dcState.dc5Allowed ? 1 : 0,
                snap.dcState.dc6Allowed ? 1 : 0,
                snap.dcState.rawDcStateEn);

    XE_DIAG_LOG("Snapshot Integrity: %s", diagStatusStr(snap.snapshotIntegrity));
}

} // namespace IntelXe
