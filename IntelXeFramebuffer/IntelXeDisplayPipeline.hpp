#pragma once

#include <stdint.h>
#include "IntelXeDisplayTopology.hpp"
#include "IntelXePHY.hpp"
#include "IntelXeDPCD.hpp"
#include "IntelXeEDID.hpp"
#include "IntelXeDisplayMode.hpp"
#include "IntelXeSurfaceManager.hpp"
#include "IntelXeMMIO.hpp"

namespace IntelXe {

enum class DisplayPipelineStage : uint8_t {
    Uninitialized = 0,
    HardwareDiscovered,
    PrerequisitesChecked,
    PanelDetected,
    DisplayModeSelected,
    MemoryPrepared,
    GGTTPrepared,
    PhyPrepared,
    LinkTrained,
    PipeConfigured,
    PlaneConfigured,
    TranscoderConfigured,
    DisplayActive,
    Failed,
    Recovering
};

struct DisplayPipelineConfig {
    PipeId          pipe              = PipeId::PipeA;
    TranscoderId    transcoder        = TranscoderId::TranscoderA;
    DdiId           ddi               = DdiId::DdiA;
    DpllId          dpll              = DpllId::Dpll0;
    uint32_t        width             = 1920;
    uint32_t        height            = 1080;
    uint32_t        pixelClockKhz     = 148500;
    PixelFormatKind format            = PixelFormatKind::XRGB8888;
    TilingMode      tiling            = TilingMode::Linear;
    bool            optInHwActivation = false; // Must be explicitly enabled; default false
};

struct DisplayPipelineStatus {
    DisplayPipelineStage    stage          = DisplayPipelineStage::Uninitialized;
    uint32_t                surfaceId      = 0;
    DpcdCapabilities        dpcd {};
    DisplayModeDesc         selectedMode {};
    ScanoutValidationResult scanoutCheck {};
    LinkTrainingResult      linkResult {};
    const char             *failureReason  = nullptr;
    bool                    edidRead       = false;
    bool                    displayActive  = false;
    bool                    rolledBack     = false;
};

// Abstract hardware display register operations (protected non-virtual dtor avoids __ZdlPv).
class IDisplayHardwareOps {
public:
    virtual bool isActivationEnabled() const = 0;
    virtual bool configurePipe(PipeId pipe, uint32_t width, uint32_t height) = 0;
    virtual bool configurePlane(PipeId pipe, const SurfaceDesc &surf,
                                const ScanoutValidationResult &scanout) = 0;
    virtual bool configureTranscoder(TranscoderId tc, const DisplayModeDesc &mode) = 0;
    virtual bool configureDdi(DdiId ddi) = 0;
    virtual bool verifyDisplayActive(PipeId pipe, TranscoderId tc, DdiId ddi) = 0;
    virtual void rollbackHardware(PipeId pipe, TranscoderId tc, DdiId ddi) = 0;

protected:
    ~IDisplayHardwareOps() = default;
};

// Tiger Lake Gen12 hardware ops (strictly disabled by default; requires opt-in + writable MMIO).
class IntelXeHardwareDisplayOps final : public IDisplayHardwareOps {
public:
    IntelXeHardwareDisplayOps() = default;
    ~IntelXeHardwareDisplayOps() = default;

    void attachMmio(IMmioAccessor *mmio) { fMmio = mmio; }
    void setActivationEnabled(bool enabled) { fEnabled = enabled; }

    bool isActivationEnabled() const override;
    bool configurePipe(PipeId pipe, uint32_t width, uint32_t height) override;
    bool configurePlane(PipeId pipe, const SurfaceDesc &surf,
                        const ScanoutValidationResult &scanout) override;
    bool configureTranscoder(TranscoderId tc, const DisplayModeDesc &mode) override;
    bool configureDdi(DdiId ddi) override;
    bool verifyDisplayActive(PipeId pipe, TranscoderId tc, DdiId ddi) override;
    void rollbackHardware(PipeId pipe, TranscoderId tc, DdiId ddi) override;

private:
    enum ModifiedBits : uint32_t {
        kModPipe       = (1U << 0),
        kModPlane      = (1U << 1),
        kModTranscoder = (1U << 2),
        kModDdi        = (1U << 3)
    };

    IMmioAccessor *fMmio             = nullptr;
    bool           fEnabled          = false;
    uint32_t       fModifiedMask     = 0;
    uint32_t       fSavedPipeSrcSzA  = 0;
    uint32_t       fSavedPlaneCtlA   = 0;
    uint32_t       fSavedPlaneStrideA = 0;
    uint32_t       fSavedPlaneSizeA  = 0;
    uint32_t       fSavedPlaneSurfA  = 0;
    uint32_t       fSavedTransDdiFuncA = 0;
    uint32_t       fSavedTransConfA  = 0;
    uint32_t       fSavedDdiBufCtlA  = 0;
};

// Centralized Display Pipeline state machine orchestrating Stages A-E.
class IntelXeDisplayPipeline {
public:
    IntelXeDisplayPipeline() = default;
    ~IntelXeDisplayPipeline();

    IntelXeDisplayPipeline(const IntelXeDisplayPipeline &) = delete;
    IntelXeDisplayPipeline &operator=(const IntelXeDisplayPipeline &) = delete;

    bool attachSubsystems(IntelXeSurfaceManager *surfMgr, IAuxTransport *aux,
                          IDisplayHardwareOps *hwOps = nullptr);
    bool executeScanoutPipeline(const DisplayEngineSnapshot &deSnap,
                                const DisplayHardwareSnapshot &hwSnap,
                                const DisplayPipelineConfig &cfg);
    void rollback();
    void resetFaultLatch() { fFaultLatched = false; }
    bool isFaultLatched() const { return fFaultLatched; }

    static const char *stageName(DisplayPipelineStage stage);
    void logDiagnostics(const DisplayEngineSnapshot &deSnap,
                        const DisplayHardwareSnapshot &hwSnap) const;

    const DisplayPipelineStatus &status() const { return fStatus; }
    const IntelXeDisplayTopology &topology() const { return fTopology; }
    const IntelXePHY &phy() const { return fPhy; }

private:
    bool failAndRecover(const char *reason, const DisplayPipelineConfig &cfg);

    IntelXeDisplayTopology fTopology {};
    IntelXePHY             fPhy {};
    IntelXeSurfaceManager *fSurfMgr = nullptr;
    IAuxTransport         *fAux     = nullptr;
    IDisplayHardwareOps   *fHwOps   = nullptr;
    DisplayPipelineStatus  fStatus {};
    bool                   fCreatedSurface = false;
    bool                   fHwConfigured   = false;
    bool                   fFaultLatched   = false;
};

} // namespace IntelXe
