#include "IntelXeDisplayTopology.hpp"

namespace IntelXe {

void IntelXeDisplayTopology::reset() {
    for (size_t i = 0; i < kPipeCount; ++i) {
        fPipes[i] = {};
    }
    for (size_t i = 0; i < kTranscoderCount; ++i) {
        fTranscoders[i] = {};
    }
    for (size_t i = 0; i < kDdiCount; ++i) {
        fDdis[i] = {};
    }
    fCdclkKhz        = 0;
    fPanelPowerOn    = false;
    fPowerClockReady = false;
    fInitialized     = false;
}

void IntelXeDisplayTopology::initTigerLakeDefaults() {
    reset();

    const PipeId pipeIds[kPipeCount] = {PipeId::PipeA, PipeId::PipeB, PipeId::PipeC};
    for (size_t i = 0; i < kPipeCount; ++i) {
        fPipes[i].id                   = pipeIds[i];
        fPipes[i].available            = true;
        fPipes[i].primaryPlane.kind    = PlaneKind::Primary;
        fPipes[i].cursorPlane.kind     = PlaneKind::Cursor;
        fPipes[i].spritePlane.kind     = PlaneKind::Sprite;
    }

    const TranscoderId tcIds[kTranscoderCount] = {
        TranscoderId::TranscoderA, TranscoderId::TranscoderB, TranscoderId::TranscoderC
    };
    for (size_t i = 0; i < kTranscoderCount; ++i) {
        fTranscoders[i].id        = tcIds[i];
        fTranscoders[i].available = true;
    }

    const DdiId ddiIds[kDdiCount] = {DdiId::DdiA, DdiId::DdiB, DdiId::DdiC};
    for (size_t i = 0; i < kDdiCount; ++i) {
        fDdis[i].id        = ddiIds[i];
        fDdis[i].phy       = defaultPhyForDdi(ddiIds[i]);
        fDdis[i].available = true;
        fDdis[i].isEdp     = (ddiIds[i] == DdiId::DdiA);
    }

    fInitialized = true;
}

PhyId IntelXeDisplayTopology::defaultPhyForDdi(DdiId ddi) {
    switch (ddi) {
        case DdiId::DdiA: return PhyId::PhyA;
        case DdiId::DdiB: return PhyId::PhyB;
        case DdiId::DdiC: return PhyId::PhyC;
        default:          return PhyId::None;
    }
}

bool IntelXeDisplayTopology::isPlaneFormatSupported(PlaneKind kind, PixelFormatKind fmt) {
    if (kind == PlaneKind::Cursor) {
        return fmt == PixelFormatKind::XRGB8888;
    }
    return fmt == PixelFormatKind::XRGB8888 || fmt == PixelFormatKind::XRGB2101010;
}

bool IntelXeDisplayTopology::checkCdclkSufficient(uint32_t pixelClockKhz, uint32_t cdclkKhz) {
    if (pixelClockKhz == 0 || cdclkKhz == 0) {
        return false;
    }
    // Tiger Lake Gen12: max 2 pixels/clock on single pipe (1 pixel/clock conservative check)
    return cdclkKhz >= pixelClockKhz;
}

bool IntelXeDisplayTopology::ingestReadOnlySnapshots(const DisplayEngineSnapshot &deSnap,
                                                     const DisplayHardwareSnapshot &hwSnap) {
    initTigerLakeDefaults();
    if (deSnap.integrity == SnapshotIntegrity::Unavailable) {
        return false;
    }

    PipeState *pipeA       = mutablePipe(PipeId::PipeA);
    TranscoderState *tcA   = mutableTranscoder(TranscoderId::TranscoderA);
    DdiState *ddiA         = mutableDdi(DdiId::DdiA);

    if (tcA && deSnap.transcoderEnabled.status == ParamStatus::Ok) {
        tcA->enabled = deSnap.transcoderEnabled.value;
        if (deSnap.displayMode.status == ParamStatus::Ok) {
            tcA->modeKind = deSnap.displayMode.value;
        }
        tcA->ddi = DdiId::DdiA;
    }

    if (ddiA && deSnap.ddiEnabled.status == ParamStatus::Ok) {
        ddiA->bufferEnabled = deSnap.ddiEnabled.value;
    }

    if (pipeA) {
        pipeA->transcoder = TranscoderId::TranscoderA;
        if (deSnap.planeWidth.status == ParamStatus::Ok &&
            deSnap.planeHeight.status == ParamStatus::Ok) {
            pipeA->srcWidth  = deSnap.planeWidth.value;
            pipeA->srcHeight = deSnap.planeHeight.value;
            pipeA->primaryPlane.width  = deSnap.planeWidth.value;
            pipeA->primaryPlane.height = deSnap.planeHeight.value;
        }
        if (deSnap.planeEnabled.status == ParamStatus::Ok) {
            pipeA->primaryPlane.enabled = deSnap.planeEnabled.value;
            pipeA->enabled              = deSnap.planeEnabled.value || (tcA && tcA->enabled);
        }
        if (deSnap.pixelFormat.status == ParamStatus::Ok) {
            pipeA->primaryPlane.format = deSnap.pixelFormat.value;
        }
        if (deSnap.tilingMode.status == ParamStatus::Ok) {
            pipeA->primaryPlane.tiling = deSnap.tilingMode.value;
        }
        if (deSnap.planeStride.status == ParamStatus::Ok) {
            pipeA->primaryPlane.strideUnits64B = deSnap.planeStride.value;
        }
        if (deSnap.surfaceAddress.status == ParamStatus::Ok ||
            deSnap.surfaceAddress.status == ParamStatus::Suspicious) {
            pipeA->primaryPlane.ggttSurfOffset = deSnap.surfaceAddress.value;
        }
    }

    fCdclkKhz     = (hwSnap.cdclk.status == DiagStatus::Valid) ? hwSnap.cdclk.freqKhz : 0;
    fPanelPowerOn = hwSnap.pps.panelPowerOn;
    fPowerClockReady = (hwSnap.auxPowerWell.anyActive &&
                        hwSnap.ddiPowerWell.anyActive &&
                        hwSnap.cdclk.status == DiagStatus::Valid &&
                        hwSnap.cdclk.freqKhz > 0);
    return true;
}

bool IntelXeDisplayTopology::bindEdpPath(PipeId pipeId, TranscoderId tcId,
                                         DdiId ddiId, DpllId dpllId) {
    if (!fInitialized) {
        return false;
    }
    PipeState *p       = mutablePipe(pipeId);
    TranscoderState *t = mutableTranscoder(tcId);
    DdiState *d        = mutableDdi(ddiId);
    if (!p || !t || !d || !p->available || !t->available || !d->available) {
        return false;
    }
    if (dpllId == DpllId::None) {
        return false;
    }
    // Tiger Lake Gen12: eDP panel on DdiA uses TranscoderA + PhyA
    if (d->isEdp && tcId != TranscoderId::TranscoderA) {
        return false;
    }

    p->transcoder = tcId;
    t->ddi        = ddiId;
    t->modeKind   = d->isEdp ? DisplayModeKind::DpSst : t->modeKind;
    d->dpll       = dpllId;
    return true;
}

bool IntelXeDisplayTopology::attachPrimarySurface(PipeId pipeId, const SurfaceDesc &surface) {
    if (!fInitialized || !surface.active || !surface.scanoutEligible) {
        return false;
    }
    PipeState *p = mutablePipe(pipeId);
    if (!p || !p->available) {
        return false;
    }
    if (!isPlaneFormatSupported(PlaneKind::Primary, surface.layout.format)) {
        return false;
    }

    p->srcWidth                    = surface.layout.width;
    p->srcHeight                   = surface.layout.height;
    p->primaryPlane.width          = surface.layout.width;
    p->primaryPlane.height         = surface.layout.height;
    p->primaryPlane.strideUnits64B = surface.layout.strideUnits64B;
    p->primaryPlane.format         = surface.layout.format;
    p->primaryPlane.tiling         = surface.layout.tiling;
    p->primaryPlane.ggttSurfOffset = surface.ggttOffset;
    p->primaryPlane.surfaceId      = surface.surfaceId;
    p->primaryPlane.enabled        = true;
    return true;
}

bool IntelXeDisplayTopology::configureCursorPlane(PipeId pipeId, uint32_t width, uint32_t height,
                                                  uint64_t ggttOffset) {
    if (!fInitialized || ggttOffset == kInvalidGgttOffset || (ggttOffset & 0xFFFULL) != 0) {
        return false;
    }
    // Gen12 cursor sizes: 64x64, 128x128, 256x256
    const bool validSize = (width == height) && (width == 64U || width == 128U || width == 256U);
    if (!validSize) {
        return false;
    }
    PipeState *p = mutablePipe(pipeId);
    if (!p || !p->available) {
        return false;
    }
    p->cursorPlane.width          = width;
    p->cursorPlane.height         = height;
    p->cursorPlane.format         = PixelFormatKind::XRGB8888;
    p->cursorPlane.tiling         = TilingMode::Linear;
    p->cursorPlane.strideUnits64B = (width * 4U) / kGen12LinearStrideAlign;
    p->cursorPlane.ggttSurfOffset = ggttOffset;
    p->cursorPlane.enabled        = true;
    return true;
}

const PipeState *IntelXeDisplayTopology::pipe(PipeId id) const {
    for (size_t i = 0; i < kPipeCount; ++i) {
        if (fPipes[i].id == id) {
            return &fPipes[i];
        }
    }
    return nullptr;
}

const TranscoderState *IntelXeDisplayTopology::transcoder(TranscoderId id) const {
    for (size_t i = 0; i < kTranscoderCount; ++i) {
        if (fTranscoders[i].id == id) {
            return &fTranscoders[i];
        }
    }
    return nullptr;
}

const DdiState *IntelXeDisplayTopology::ddi(DdiId id) const {
    for (size_t i = 0; i < kDdiCount; ++i) {
        if (fDdis[i].id == id) {
            return &fDdis[i];
        }
    }
    return nullptr;
}

PipeState *IntelXeDisplayTopology::mutablePipe(PipeId id) {
    for (size_t i = 0; i < kPipeCount; ++i) {
        if (fPipes[i].id == id) {
            return &fPipes[i];
        }
    }
    return nullptr;
}

TranscoderState *IntelXeDisplayTopology::mutableTranscoder(TranscoderId id) {
    for (size_t i = 0; i < kTranscoderCount; ++i) {
        if (fTranscoders[i].id == id) {
            return &fTranscoders[i];
        }
    }
    return nullptr;
}

DdiState *IntelXeDisplayTopology::mutableDdi(DdiId id) {
    for (size_t i = 0; i < kDdiCount; ++i) {
        if (fDdis[i].id == id) {
            return &fDdis[i];
        }
    }
    return nullptr;
}

} // namespace IntelXe
