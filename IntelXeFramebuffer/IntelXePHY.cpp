#include "IntelXePHY.hpp"
#include "IntelXeRegisters.hpp"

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

bool IntelXePHY::ensureEdpLinkActive(IMmioAccessor &mmio, IAuxTransport &aux,
                                     const DisplayHardwareSnapshot &hwSnap) {
    uint32_t ddiCtl = 0;
    if (!mmio.read32(Regs::kDdiBufCtlA, ddiCtl)) {
        return false;
    }
    if ((ddiCtl & Regs::kDdiBufCtlEnable) != 0U) {
        return true; // Firmware / GOP link already active
    }
    if (!mmio.isWritable()) {
        return false;
    }

    DpcdCapabilities dpcd {};
    if (IntelXeDPCD::readCapabilities(aux, dpcd) != AuxStatus::Ok || !dpcd.valid) {
        return false;
    }

    PhyChannelConfig phyCfg {};
    phyCfg.phy       = PhyId::PhyA;
    phyCfg.ddi       = DdiId::DdiA;
    phyCfg.dpll      = DpllId::Dpll0;
    phyCfg.linkRate  = dpcd.maxLinkRate;
    phyCfg.laneCount = dpcd.maxLaneCount;
    if (!checkPrerequisites(hwSnap, phyCfg)) {
        return false;
    }

    LinkTrainingConfig ltCfg {};
    ltCfg.linkRate        = dpcd.maxLinkRate;
    ltCfg.laneCount       = dpcd.maxLaneCount;
    ltCfg.enhancedFraming = dpcd.enhancedFraming;
    ltCfg.tps3Supported   = dpcd.tps3Supported;
    if (!IntelXeLinkTraining::validateConfig(ltCfg, dpcd)) {
        return false;
    }

    if (!mmio.write32(Regs::kDdiBufCtlA, ddiCtl | Regs::kDdiBufCtlEnable)) {
        return false;
    }
    const LinkTrainingResult ltRes = IntelXeLinkTraining::run(aux, ltCfg);
    if (ltRes.state != LinkTrainingState::Trained) {
        (void)mmio.write32(Regs::kDdiBufCtlA, ddiCtl);
        return false;
    }
    return true;
}

} // namespace IntelXe
