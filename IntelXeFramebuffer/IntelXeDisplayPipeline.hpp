#pragma once

#include <stdint.h>
#include "IntelXeDisplayTopology.hpp"
#include "IntelXePHY.hpp"
#include "IntelXeDPCD.hpp"
#include "IntelXeSurfaceManager.hpp"

namespace IntelXe {

enum class DisplayPipelineStage : uint8_t {
    Uninitialized = 0,
    PrerequisitesChecked,
    TopologyBound,
    SurfaceReady,
    PhyPrepared,
    LinkTrained,
    PipelineReady,
    Failed,
    RolledBack
};

struct DisplayPipelineConfig {
    PipeId          pipe          = PipeId::PipeA;
    TranscoderId    transcoder    = TranscoderId::TranscoderA;
    DdiId           ddi           = DdiId::DdiA;
    DpllId          dpll          = DpllId::Dpll0;
    uint32_t        width         = 1920;
    uint32_t        height        = 1080;
    uint32_t        pixelClockKhz = 148500;
    PixelFormatKind format        = PixelFormatKind::XRGB8888;
    TilingMode      tiling        = TilingMode::Linear;
    DpLinkRate      linkRate      = DpLinkRate::Hbr;
    uint8_t         laneCount     = 2;
};

struct DisplayPipelineStatus {
    DisplayPipelineStage    stage         = DisplayPipelineStage::Uninitialized;
    uint32_t                surfaceId     = 0;
    ScanoutValidationResult scanoutCheck {};
    LinkTrainingResult      linkResult {};
    const char             *failureReason = nullptr;
    bool                    rolledBack    = false;
};

// Centralized Display Pipeline state machine orchestrating Stages A-D.
// Guarantees deterministic rollback/cleanup on failure at any stage.
class IntelXeDisplayPipeline {
public:
    IntelXeDisplayPipeline() = default;
    ~IntelXeDisplayPipeline();

    IntelXeDisplayPipeline(const IntelXeDisplayPipeline &) = delete;
    IntelXeDisplayPipeline &operator=(const IntelXeDisplayPipeline &) = delete;

    bool attachSubsystems(IntelXeSurfaceManager *surfMgr, IAuxTransport *aux);
    bool prepare(const DisplayEngineSnapshot &deSnap,
                 const DisplayHardwareSnapshot &hwSnap,
                 const DisplayPipelineConfig &cfg);
    void rollback();

    const DisplayPipelineStatus &status() const { return fStatus; }
    const IntelXeDisplayTopology &topology() const { return fTopology; }
    const IntelXePHY &phy() const { return fPhy; }

private:
    IntelXeDisplayTopology fTopology {};
    IntelXePHY             fPhy {};
    IntelXeSurfaceManager *fSurfMgr = nullptr;
    IAuxTransport         *fAux     = nullptr;
    DisplayPipelineStatus  fStatus {};
    bool                   fCreatedSurface = false;
};

} // namespace IntelXe
