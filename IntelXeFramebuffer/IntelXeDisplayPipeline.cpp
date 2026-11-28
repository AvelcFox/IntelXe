#include "IntelXeDisplayPipeline.hpp"

namespace IntelXe {

IntelXeDisplayPipeline::~IntelXeDisplayPipeline() {
    rollback();
}

bool IntelXeDisplayPipeline::attachSubsystems(IntelXeSurfaceManager *surfMgr, IAuxTransport *aux) {
    rollback();
    if (!surfMgr || !surfMgr->isInitialized() || !aux) {
        return false;
    }
    fSurfMgr = surfMgr;
    fAux     = aux;
    return true;
}

void IntelXeDisplayPipeline::rollback() {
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
    if (prevStage == DisplayPipelineStage::Failed) {
        fStatus.stage         = DisplayPipelineStage::RolledBack;
        fStatus.failureReason = prevReason;
        fStatus.rolledBack    = true;
    } else {
        fStatus.stage = DisplayPipelineStage::Uninitialized;
    }
}

bool IntelXeDisplayPipeline::prepare(const DisplayEngineSnapshot &deSnap,
                                     const DisplayHardwareSnapshot &hwSnap,
                                     const DisplayPipelineConfig &cfg) {
    if (!fSurfMgr || !fSurfMgr->isInitialized() || !fAux) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = "subsystems_not_attached";
        return false;
    }

    // Reset any prior active pipeline cleanly
    if (fCreatedSurface) {
        rollback();
    }
    fStatus = {};

    // Stage 1: Ingest read-only snapshots & check Power/CDCLK/Panel prerequisites
    if (!fTopology.ingestReadOnlySnapshots(deSnap, hwSnap)) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = "snapshots_unavailable";
        return false;
    }
    if (!fTopology.hasPowerAndClockPrereqs() || !fTopology.panelPowerOn()) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = "power_or_panel_prereqs_failed";
        return false;
    }
    if (!IntelXeDisplayTopology::checkCdclkSufficient(cfg.pixelClockKhz, fTopology.cdclkKhz())) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = "cdclk_insufficient_for_pixel_clock";
        return false;
    }
    fStatus.stage = DisplayPipelineStage::PrerequisitesChecked;

    // Stage 2: Bind Pipe -> Transcoder -> DDI -> PHY -> DPLL topology
    if (!fTopology.bindEdpPath(cfg.pipe, cfg.transcoder, cfg.ddi, cfg.dpll)) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = "topology_bind_failed";
        rollback();
        return false;
    }
    fStatus.stage = DisplayPipelineStage::TopologyBound;

    // Stage 3: Create Surface, bind to GGTT, validate scanout & attach to Primary Plane
    SurfaceCreateParams sp {};
    sp.width       = cfg.width;
    sp.height      = cfg.height;
    sp.format      = cfg.format;
    sp.tiling      = cfg.tiling;
    sp.cpuVisible  = true;
    sp.scanoutGoal = true;

    if (!fSurfMgr->createSurface(sp, fStatus.surfaceId)) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = "surface_creation_failed";
        rollback();
        return false;
    }
    fCreatedSurface = true;

    if (!fSurfMgr->bindToGgtt(fStatus.surfaceId, GgttCachePolicy::Uncached)) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = "ggtt_bind_failed";
        rollback();
        return false;
    }

    fStatus.scanoutCheck = fSurfMgr->validateForScanout(fStatus.surfaceId);
    if (!fStatus.scanoutCheck.eligible) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = fStatus.scanoutCheck.reason;
        rollback();
        return false;
    }

    const SurfaceDesc *surf = fSurfMgr->getSurface(fStatus.surfaceId);
    if (!surf || !fTopology.attachPrimarySurface(cfg.pipe, *surf)) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = "plane_surface_attach_failed";
        rollback();
        return false;
    }
    fStatus.stage = DisplayPipelineStage::SurfaceReady;

    // Stage 4: Prepare Combo PHY & DDI channel (software model; zero MMIO writes)
    PhyChannelConfig phyCfg {};
    phyCfg.phy          = IntelXeDisplayTopology::defaultPhyForDdi(cfg.ddi);
    phyCfg.ddi          = cfg.ddi;
    phyCfg.dpll         = cfg.dpll;
    phyCfg.linkRate     = cfg.linkRate;
    phyCfg.laneCount    = cfg.laneCount;
    phyCfg.voltageSwing = 0;
    phyCfg.preEmphasis  = 0;

    if (!fPhy.prepareChannel(hwSnap, phyCfg)) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = fPhy.state().statusReason;
        rollback();
        return false;
    }
    fStatus.stage = DisplayPipelineStage::PhyPrepared;

    // Stage 5: Read DPCD & run eDP Link Training via IAuxTransport
    DpcdCapabilities dpcdCaps {};
    const AuxStatus dpcdSt = IntelXeDPCD::readCapabilities(*fAux, dpcdCaps);
    if (dpcdSt != AuxStatus::Ok) {
        fStatus.linkResult.lastAuxStatus = dpcdSt;
        fStatus.stage                    = DisplayPipelineStage::Failed;
        fStatus.failureReason            = "dpcd_read_failed";
        rollback();
        return false;
    }

    LinkTrainingConfig ltCfg {};
    ltCfg.linkRate        = cfg.linkRate;
    ltCfg.laneCount       = cfg.laneCount;
    ltCfg.enhancedFraming = dpcdCaps.enhancedFraming;
    ltCfg.tps3Supported   = dpcdCaps.tps3Supported;

    if (!IntelXeLinkTraining::validateConfig(ltCfg, dpcdCaps)) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = "link_config_unsupported_by_sink";
        rollback();
        return false;
    }

    fStatus.linkResult = IntelXeLinkTraining::run(*fAux, ltCfg);
    if (fStatus.linkResult.state != LinkTrainingState::Trained) {
        fStatus.stage         = DisplayPipelineStage::Failed;
        fStatus.failureReason = "link_training_failed";
        rollback();
        return false;
    }
    fStatus.stage = DisplayPipelineStage::LinkTrained;

    // Stage 6: Pipeline prepared and validated (MMIO plane/pipe activation remains gated)
    fStatus.stage = DisplayPipelineStage::PipelineReady;
    return true;
}

} // namespace IntelXe
