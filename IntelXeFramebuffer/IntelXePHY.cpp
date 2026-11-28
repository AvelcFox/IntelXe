#include "IntelXePHY.hpp"

namespace IntelXe {

bool IntelXePHY::isValidSwingPreEmph(uint8_t swing, uint8_t preEmph) {
    return (swing <= 3U) && (preEmph <= 3U) && ((swing + preEmph) <= 3U);
}

uint32_t IntelXePHY::phyMiscOffset(PhyId phy) {
    switch (phy) {
        case PhyId::PhyA: return PhyReg::kPhyMiscA;
        case PhyId::PhyB: return PhyReg::kPhyMiscB;
        default:          return 0U;
    }
}

bool IntelXePHY::checkPrerequisites(const DisplayHardwareSnapshot &hwSnap,
                                    const PhyChannelConfig &cfg) {
    if (cfg.phy == PhyId::None || cfg.ddi == DdiId::None || cfg.dpll == DpllId::None) {
        return false;
    }
    if (cfg.phy != IntelXeDisplayTopology::defaultPhyForDdi(cfg.ddi)) {
        return false;
    }
    if (IntelXeDPCD::linkRateCodeToKhz(static_cast<uint8_t>(cfg.linkRate)) == 0) {
        return false;
    }
    if (cfg.laneCount != 1U && cfg.laneCount != 2U && cfg.laneCount != 4U) {
        return false;
    }
    if (!isValidSwingPreEmph(cfg.voltageSwing, cfg.preEmphasis)) {
        return false;
    }
    if (!hwSnap.auxPowerWell.anyActive || !hwSnap.ddiPowerWell.anyActive) {
        return false;
    }
    if (hwSnap.cdclk.status != DiagStatus::Valid || hwSnap.cdclk.freqKhz == 0) {
        return false;
    }
    return true;
}

bool IntelXePHY::prepareChannel(const DisplayHardwareSnapshot &hwSnap,
                                const PhyChannelConfig &cfg) {
    reset();
    fState.config = cfg;

    if (!checkPrerequisites(hwSnap, cfg)) {
        fState.prereqsValid    = false;
        fState.prepared        = false;
        fState.hardwareWritten = false;
        fState.statusReason    = "phy_prerequisites_not_met";
        return false;
    }

    fState.prereqsValid    = true;
    fState.prepared        = true;
    fState.hardwareWritten = false; // MMIO writes remain disabled in current stage
    fState.statusReason    = "phy_prepared_software_only";
    return true;
}

void IntelXePHY::reset() {
    fState = {};
}

} // namespace IntelXe
