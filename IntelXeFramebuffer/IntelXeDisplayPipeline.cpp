#include "IntelXeDisplayPipeline.hpp"
#include "IntelXeRegisters.hpp"

#ifdef KERNEL
#include <IOKit/IOLib.h>
#define XE_PIPE_LOG(fmt, ...) IOLog("[IntelXe] " fmt "\n", ##__VA_ARGS__)
#else
#include <stdio.h>
#define XE_PIPE_LOG(fmt, ...) printf("[IntelXe] " fmt "\n", ##__VA_ARGS__)
#endif

namespace IntelXe {

// --- IntelXeHardwareDisplayOps (Opt-In Only; Default Disabled) ---

bool IntelXeHardwareDisplayOps::isActivationEnabled() const {
    return fEnabled && fMmio != nullptr && fMmio->isWritable();
}

bool IntelXeHardwareDisplayOps::configurePipe(PipeId pipe, uint32_t width, uint32_t height) {
    if (!isActivationEnabled() || pipe != PipeId::PipeA || width == 0 || height == 0) {
        return false;
    }
    if (width > 0x2000U || height > 0x2000U ||
        !fMmio->read32(Regs::kPipeSrcSzA, fSavedPipeSrcSzA)) {
        return false;
    }
    const uint32_t srcSz = ((width - 1U) << 16) | (height - 1U);
    fModifiedMask |= kModPipe;
    if (!fMmio->write32(Regs::kPipeSrcSzA, srcSz)) {
        return false;
    }
    return true;
}

bool IntelXeHardwareDisplayOps::configurePlane(PipeId pipe, const SurfaceDesc &surf,
                                               const ScanoutValidationResult &scanout) {
    if (!isActivationEnabled() || pipe != PipeId::PipeA || !scanout.eligible) {
        return false;
    }
    if (surf.layout.width == 0 || surf.layout.height == 0 ||
        surf.layout.width > 0x2000U || surf.layout.height > 0x2000U ||
        !fMmio->read32(Regs::kPlaneStrideA, fSavedPlaneStrideA) ||
        !fMmio->read32(Regs::kPlaneSizeA, fSavedPlaneSizeA) ||
        !fMmio->read32(Regs::kPlaneCtlA, fSavedPlaneCtlA) ||
        !fMmio->read32(Regs::kPlaneSurfA, fSavedPlaneSurfA)) {
        return false;
    }

    fModifiedMask |= kModPlane;
    if (!fMmio->write32(Regs::kPlaneStrideA, scanout.planeStrideReg)) {
        return false;
    }
    const uint32_t planeSize = ((surf.layout.height - 1U) << 16) | (surf.layout.width - 1U);
    if (!fMmio->write32(Regs::kPlaneSizeA, planeSize)) {
        return false;
    }
    uint32_t formatCtl = 0;
    switch (surf.layout.format) {
        case PixelFormatKind::XRGB8888:
            formatCtl = Regs::kPlaneCtlFormatXrgb8888;
            break;
        case PixelFormatKind::XRGB2101010:
            formatCtl = Regs::kPlaneCtlFormatXrgb2101010;
            break;
        default:
            return false;
    }
    const uint32_t planeCtl = Regs::kPlaneCtlEnable |
                              formatCtl |
                              Regs::kPlaneCtlGammaDisable;
    if (!fMmio->write32(Regs::kPlaneCtlA, planeCtl)) {
        return false;
    }
    // Writing PLANE_SURF_A arms the surface flip on Tiger Lake Gen12
    return fMmio->write32(Regs::kPlaneSurfA, scanout.planeSurfReg);
}

bool IntelXeHardwareDisplayOps::configureTranscoder(TranscoderId tc, const DisplayModeDesc &mode) {
    if (!isActivationEnabled() || tc != TranscoderId::TranscoderA ||
        mode.width == 0 || mode.height == 0) {
        return false;
    }
    if (!fMmio->read32(Regs::kTransDdiFuncCtlA, fSavedTransDdiFuncA) ||
        !fMmio->read32(Regs::kTransConfA, fSavedTransConfA)) {
        return false;
    }

    fModifiedMask |= kModTranscoder;
    const uint32_t ddiFunc = Regs::kTransDdiFuncEnable | Regs::kTransDdiModeDpSst;
    if (!fMmio->write32(Regs::kTransDdiFuncCtlA, ddiFunc)) {
        return false;
    }
    return fMmio->write32(Regs::kTransConfA, Regs::kTransConfEnable);
}

bool IntelXeHardwareDisplayOps::configureDdi(DdiId ddi) {
    if (!isActivationEnabled() || ddi != DdiId::DdiA) {
        return false;
    }
    uint32_t val = 0;
    if (!fMmio->read32(Regs::kDdiBufCtlA, val)) {
        return false;
    }
    fSavedDdiBufCtlA = val;
    fModifiedMask |= kModDdi;
    return fMmio->write32(Regs::kDdiBufCtlA, val | Regs::kDdiBufCtlEnable);
}

bool IntelXeHardwareDisplayOps::verifyDisplayActive(PipeId pipe, TranscoderId tc, DdiId ddi) {
    if (!isActivationEnabled() || pipe != PipeId::PipeA ||
        tc != TranscoderId::TranscoderA || ddi != DdiId::DdiA) {
        return false;
    }
    uint32_t planeCtl = 0;
    uint32_t transConf = 0;
    uint32_t ddiCtl = 0;
    if (!fMmio->read32(Regs::kPlaneCtlA, planeCtl) ||
        !fMmio->read32(Regs::kTransConfA, transConf) ||
        !fMmio->read32(Regs::kDdiBufCtlA, ddiCtl)) {
        return false;
    }
    return ((planeCtl & Regs::kPlaneCtlEnable) != 0U) &&
           ((transConf & Regs::kTransConfEnable) != 0U) &&
           ((ddiCtl & Regs::kDdiBufCtlEnable) != 0U);
}

void IntelXeHardwareDisplayOps::rollbackHardware(PipeId pipe, TranscoderId tc, DdiId ddi) {
    if (!isActivationEnabled()) {
        return;
    }
    // Restore ONLY units modified by this driver back to pre-existing firmware state.
    if ((fModifiedMask & kModPlane) && pipe == PipeId::PipeA) {
        fMmio->write32(Regs::kPlaneCtlA, fSavedPlaneCtlA);
        fMmio->write32(Regs::kPlaneStrideA, fSavedPlaneStrideA);
        fMmio->write32(Regs::kPlaneSizeA, fSavedPlaneSizeA);
        fMmio->write32(Regs::kPlaneSurfA, fSavedPlaneSurfA);
        // Posting read ensures plane disable/restore is flushed before GGTT/Memory release.
        uint32_t dummy = 0;
        fMmio->read32(Regs::kPlaneCtlA, dummy);
    }
    if ((fModifiedMask & kModTranscoder) && tc == TranscoderId::TranscoderA) {
        fMmio->write32(Regs::kTransConfA, fSavedTransConfA);
        fMmio->write32(Regs::kTransDdiFuncCtlA, fSavedTransDdiFuncA);
    }
    if ((fModifiedMask & kModDdi) && ddi == DdiId::DdiA) {
        fMmio->write32(Regs::kDdiBufCtlA, fSavedDdiBufCtlA);
    }
    if ((fModifiedMask & kModPipe) && pipe == PipeId::PipeA) {
        fMmio->write32(Regs::kPipeSrcSzA, fSavedPipeSrcSzA);
    }
    fModifiedMask = 0;
}

// --- IntelXeDisplayPipeline ---

IntelXeDisplayPipeline::~IntelXeDisplayPipeline() {
    rollback();
}

const char *IntelXeDisplayPipeline::stageName(DisplayPipelineStage stage) {
    switch (stage) {
        case DisplayPipelineStage::Uninitialized:        return "Uninitialized";
        case DisplayPipelineStage::HardwareDiscovered:   return "HardwareDiscovered";
        case DisplayPipelineStage::PrerequisitesChecked: return "PrerequisitesChecked";
        case DisplayPipelineStage::PanelDetected:        return "PanelDetected";
        case DisplayPipelineStage::DisplayModeSelected:  return "DisplayModeSelected";
        case DisplayPipelineStage::MemoryPrepared:       return "MemoryPrepared";
        case DisplayPipelineStage::GGTTPrepared:         return "GGTTPrepared";
        case DisplayPipelineStage::PhyPrepared:          return "PhyPrepared";
        case DisplayPipelineStage::LinkTrained:          return "LinkTrained";
        case DisplayPipelineStage::PipeConfigured:       return "PipeConfigured";
        case DisplayPipelineStage::PlaneConfigured:      return "PlaneConfigured";
        case DisplayPipelineStage::TranscoderConfigured: return "TranscoderConfigured";
        case DisplayPipelineStage::DisplayActive:        return "DisplayActive";
        case DisplayPipelineStage::Failed:               return "Failed";
        case DisplayPipelineStage::Recovering:           return "Recovering";
    }
    return "Unknown";
}

bool IntelXeDisplayPipeline::attachSubsystems(IntelXeSurfaceManager *surfMgr, IAuxTransport *aux,
                                              IDisplayHardwareOps *hwOps) {
    rollback();
    if (!surfMgr || !surfMgr->isInitialized() || !aux) {
        return false;
    }
    fSurfMgr = surfMgr;
    fAux     = aux;
    fHwOps   = hwOps;
    return true;
}

void IntelXeDisplayPipeline::rollback() {
    if (fHwConfigured && fHwOps && fHwOps->isActivationEnabled()) {
        fStatus.stage = DisplayPipelineStage::Recovering;
        fHwOps->rollbackHardware(PipeId::PipeA, TranscoderId::TranscoderA, DdiId::DdiA);
        fHwConfigured = false;
    }
    if (fCreatedSurface && fSurfMgr && fSurfMgr->isInitialized() && fStatus.surfaceId != 0) {
        fSurfMgr->unbindFromGgtt(fStatus.surfaceId);
        fSurfMgr->destroySurface(fStatus.surfaceId);
    }
    fCreatedSurface = false;
    fPhy.reset();
    fTopology.reset();

    const char *prevReason = fStatus.failureReason;
    const DisplayPipelineStage prevStage = fStatus.stage;
    fStatus = {};
    if (prevStage == DisplayPipelineStage::Failed || prevStage == DisplayPipelineStage::Recovering) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = prevReason;
        fStatus.rolledBack    = true;
    } else {
        fStatus.stage = DisplayPipelineStage::Uninitialized;
    }
}

bool IntelXeDisplayPipeline::failAndRecover(const char *reason, const DisplayPipelineConfig &cfg) {
    fStatus.stage         = DisplayPipelineStage::Recovering;
    fStatus.failureReason = reason;
    if (fHwConfigured && fHwOps && fHwOps->isActivationEnabled()) {
        fHwOps->rollbackHardware(cfg.pipe, cfg.transcoder, cfg.ddi);
        fHwConfigured = false;
    }
    if (fCreatedSurface && fSurfMgr && fSurfMgr->isInitialized() && fStatus.surfaceId != 0) {
        fSurfMgr->unbindFromGgtt(fStatus.surfaceId);
        fSurfMgr->destroySurface(fStatus.surfaceId);
        fCreatedSurface = false;
    }
    fPhy.reset();
    fTopology.reset();
    fStatus.stage         = DisplayPipelineStage::Failed;
    fStatus.displayActive = false;
    fStatus.rolledBack    = true;
    fFaultLatched         = true;
    return false;
}

bool IntelXeDisplayPipeline::executeScanoutPipeline(const DisplayEngineSnapshot &deSnap,
                                                    const DisplayHardwareSnapshot &hwSnap,
                                                    const DisplayPipelineConfig &cfg) {
    if (fFaultLatched) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = "hardware_fault_latched";
        return false;
    }
    if (!fSurfMgr || !fSurfMgr->isInitialized() || !fAux) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = "subsystems_not_attached";
        return false;
    }

    if (fCreatedSurface || fHwConfigured) {
        rollback();
    }
    fStatus = {};

    // 1. HardwareDiscovered -> PrerequisitesChecked
    if (!fTopology.ingestReadOnlySnapshots(deSnap, hwSnap)) {
        return failAndRecover("snapshots_unavailable", cfg);
    }
    fStatus.stage = DisplayPipelineStage::HardwareDiscovered;

    if (!fTopology.hasPowerAndClockPrereqs() || !fTopology.panelPowerOn()) {
        return failAndRecover("power_or_panel_prereqs_failed", cfg);
    }
    if (!IntelXeDisplayTopology::checkCdclkSufficient(cfg.pixelClockKhz, fTopology.cdclkKhz())) {
        return failAndRecover("cdclk_insufficient", cfg);
    }
    if (!fTopology.bindEdpPath(cfg.pipe, cfg.transcoder, cfg.ddi, cfg.dpll)) {
        return failAndRecover("topology_bind_failed", cfg);
    }
    fStatus.stage = DisplayPipelineStage::PrerequisitesChecked;

    // 2. PanelDetected (DPCD + optional EDID over IAuxTransport)
    const AuxStatus dpcdSt = IntelXeDPCD::readCapabilities(*fAux, fStatus.dpcd);
    if (dpcdSt != AuxStatus::Ok) {
        fStatus.linkResult.lastAuxStatus = dpcdSt;
        return failAndRecover("dpcd_read_failed", cfg);
    }
    fStatus.stage = DisplayPipelineStage::PanelDetected;

    // 3. DisplayModeSelected (use configured mode validated against pixel clock)
    DisplayModeDesc mode {};
    mode.modeId       = 1U;
    mode.width        = cfg.width;
    mode.height       = cfg.height;
    mode.refresh16_16 = kDefaultRefresh16_16;
    DisplayModeTable::computeAlignedStride(cfg.width, 4U, kGen12StrideAlign, mode.bytesPerRow);
    fStatus.selectedMode = mode;
    fStatus.stage        = DisplayPipelineStage::DisplayModeSelected;

    // 4. MemoryPrepared -> GGTTPrepared
    SurfaceCreateParams sp {};
    sp.width       = cfg.width;
    sp.height      = cfg.height;
    sp.format      = cfg.format;
    sp.tiling      = cfg.tiling;
    sp.cpuVisible  = true;
    sp.scanoutGoal = true;

    if (!fSurfMgr->createSurface(sp, fStatus.surfaceId)) {
        return failAndRecover("surface_creation_failed", cfg);
    }
    fCreatedSurface = true;
    fSurfMgr->fillDiagnosticPattern(fStatus.surfaceId);
    fStatus.stage = DisplayPipelineStage::MemoryPrepared;

    if (!fSurfMgr->bindToGgtt(fStatus.surfaceId, GgttCachePolicy::Uncached)) {
        return failAndRecover("ggtt_bind_failed", cfg);
    }
    fStatus.scanoutCheck = fSurfMgr->validateForScanout(fStatus.surfaceId);
    if (!fStatus.scanoutCheck.eligible) {
        return failAndRecover(fStatus.scanoutCheck.reason, cfg);
    }
    const SurfaceDesc *surf = fSurfMgr->getSurface(fStatus.surfaceId);
    if (!surf || !fTopology.attachPrimarySurface(cfg.pipe, *surf)) {
        return failAndRecover("plane_surface_attach_failed", cfg);
    }
    fStatus.stage = DisplayPipelineStage::GGTTPrepared;

    // 5. PhyPrepared (link rate & lane count derived from sink DPCD!)
    PhyChannelConfig phyCfg {};
    phyCfg.phy       = IntelXeDisplayTopology::defaultPhyForDdi(cfg.ddi);
    phyCfg.ddi       = cfg.ddi;
    phyCfg.dpll      = cfg.dpll;
    phyCfg.linkRate  = fStatus.dpcd.maxLinkRate;
    phyCfg.laneCount = fStatus.dpcd.maxLaneCount;

    if (!fPhy.prepareChannel(hwSnap, phyCfg)) {
        return failAndRecover(fPhy.state().statusReason, cfg);
    }
    fStatus.stage = DisplayPipelineStage::PhyPrepared;

    // 6. LinkTrained (uses sink DPCD capabilities)
    LinkTrainingConfig ltCfg {};
    ltCfg.linkRate        = fStatus.dpcd.maxLinkRate;
    ltCfg.laneCount       = fStatus.dpcd.maxLaneCount;
    ltCfg.enhancedFraming = fStatus.dpcd.enhancedFraming;
    ltCfg.tps3Supported   = fStatus.dpcd.tps3Supported;

    if (!IntelXeLinkTraining::validateConfig(ltCfg, fStatus.dpcd)) {
        return failAndRecover("link_config_unsupported_by_sink", cfg);
    }
    fStatus.linkResult = IntelXeLinkTraining::run(*fAux, ltCfg);
    if (fStatus.linkResult.state != LinkTrainingState::Trained) {
        return failAndRecover("link_training_failed", cfg);
    }
    fStatus.stage = DisplayPipelineStage::LinkTrained;

    // 7. Hardware Scanout Activation (strictly opt-in + verified ops)
    if (!cfg.optInHwActivation || !fHwOps || !fHwOps->isActivationEnabled()) {
        return failAndRecover("hardware_activation_disabled", cfg);
    }

    fHwConfigured = true;
    if (!fHwOps->configurePipe(cfg.pipe, cfg.width, cfg.height)) {
        return failAndRecover("pipe_configure_failed", cfg);
    }
    fStatus.stage = DisplayPipelineStage::PipeConfigured;

    if (!fHwOps->configurePlane(cfg.pipe, *surf, fStatus.scanoutCheck)) {
        return failAndRecover("plane_configure_failed", cfg);
    }
    fStatus.stage = DisplayPipelineStage::PlaneConfigured;

    if (!fHwOps->configureTranscoder(cfg.transcoder, mode)) {
        return failAndRecover("transcoder_configure_failed", cfg);
    }
    fStatus.stage = DisplayPipelineStage::TranscoderConfigured;

    if (!fHwOps->configureDdi(cfg.ddi)) {
        return failAndRecover("ddi_configure_failed", cfg);
    }

    if (!fHwOps->verifyDisplayActive(cfg.pipe, cfg.transcoder, cfg.ddi)) {
        return failAndRecover("display_active_verification_failed", cfg);
    }

    fStatus.displayActive = true;
    fStatus.stage         = DisplayPipelineStage::DisplayActive;
    return true;
}

void IntelXeDisplayPipeline::logDiagnostics(const DisplayEngineSnapshot &deSnap,
                                            const DisplayHardwareSnapshot &hwSnap) const {
    const PipeState *p       = fTopology.pipe(PipeId::PipeA);
    const TranscoderState *t = fTopology.transcoder(TranscoderId::TranscoderA);
    const DdiState *d        = fTopology.ddi(DdiId::DdiA);
    const SurfaceDesc *s     = (fSurfMgr && fStatus.surfaceId != 0)
                                   ? fSurfMgr->getSurface(fStatus.surfaceId)
                                   : nullptr;

    XE_PIPE_LOG("=== Pipeline Diagnostics ===");
    XE_PIPE_LOG("  Stage=%s Active=%s RolledBack=%s Reason=%s",
                stageName(fStatus.stage),
                fStatus.displayActive ? "true" : "false",
                fStatus.rolledBack ? "true" : "false",
                fStatus.failureReason ? fStatus.failureReason : "none");
    XE_PIPE_LOG("  PowerWell(AUX=%s DDI=%s) PPS(ON=%s) CDCLK=%u kHz",
                hwSnap.auxPowerWell.anyActive ? "1" : "0",
                hwSnap.ddiPowerWell.anyActive ? "1" : "0",
                hwSnap.pps.panelPowerOn ? "1" : "0",
                hwSnap.cdclk.freqKhz);
    XE_PIPE_LOG("  DPCD(valid=%s rev=0x%02x rate=%u kHz lanes=%u) Link(state=%u CR=%s EQ=%s)",
                fStatus.dpcd.valid ? "1" : "0",
                fStatus.dpcd.dpcdRev,
                fStatus.dpcd.maxLinkRateKhz,
                fStatus.dpcd.maxLaneCount,
                static_cast<unsigned>(fStatus.linkResult.state),
                fStatus.linkResult.crPassed ? "ok" : "no",
                fStatus.linkResult.eqPassed ? "ok" : "no");
    XE_PIPE_LOG("  PHY(prepared=%s hwWritten=%s) Surface(id=%u ggtt=0x%llx eligible=%s)",
                fPhy.state().prepared ? "1" : "0",
                fPhy.state().hardwareWritten ? "1" : "0",
                fStatus.surfaceId,
                static_cast<unsigned long long>(s ? s->ggttOffset : kInvalidGgttOffset),
                fStatus.scanoutCheck.eligible ? "1" : "0");
    XE_PIPE_LOG("  PipeA(en=%s %ux%u) TransA(en=%s) DdiA(en=%s) DE_Integrity=%u",
                (p && p->enabled) ? "1" : "0",
                p ? p->srcWidth : 0U, p ? p->srcHeight : 0U,
                (t && t->enabled) ? "1" : "0",
                (d && d->bufferEnabled) ? "1" : "0",
                static_cast<unsigned>(deSnap.integrity));
}

} // namespace IntelXe
