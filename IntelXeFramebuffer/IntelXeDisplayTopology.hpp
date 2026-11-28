#pragma once

#include <stdint.h>
#include <stddef.h>
#include "Shared/IntelXeTypes.hpp"
#include "IntelXeMMIO.hpp"
#include "IntelXeDisplayDiagnostics.hpp"
#include "IntelXeSurfaceManager.hpp"

namespace IntelXe {

enum class PipeId : uint8_t {
    None = 0,
    PipeA,
    PipeB,
    PipeC
};

enum class TranscoderId : uint8_t {
    None = 0,
    TranscoderA, // On Tiger Lake Gen12, eDP uses Transcoder A (no separate Transcoder EDP)
    TranscoderB,
    TranscoderC
};

enum class DdiId : uint8_t {
    None = 0,
    DdiA, // Built-in eDP on Tiger Lake-U
    DdiB,
    DdiC
};

enum class PhyId : uint8_t {
    None = 0,
    PhyA,
    PhyB,
    PhyC
};

enum class DpllId : uint8_t {
    None = 0,
    Dpll0,
    Dpll1,
    Dpll4
};

enum class PlaneKind : uint8_t {
    Primary = 0,
    Cursor,
    Sprite
};

struct PlaneState {
    PlaneKind       kind            = PlaneKind::Primary;
    bool            enabled         = false;
    uint32_t        width           = 0;
    uint32_t        height          = 0;
    uint32_t        strideUnits64B  = 0;
    PixelFormatKind format          = PixelFormatKind::Unknown;
    TilingMode      tiling          = TilingMode::Unknown;
    uint64_t        ggttSurfOffset  = kInvalidGgttOffset;
    uint32_t        surfaceId       = 0;
};

struct PipeState {
    PipeId       id            = PipeId::None;
    bool         available     = false;
    bool         enabled       = false;
    uint32_t     srcWidth      = 0;
    uint32_t     srcHeight     = 0;
    TranscoderId transcoder    = TranscoderId::None;
    PlaneState   primaryPlane {};
    PlaneState   cursorPlane {};
    PlaneState   spritePlane {};
};

struct TranscoderState {
    TranscoderId    id        = TranscoderId::None;
    bool            available = false;
    bool            enabled   = false;
    DdiId           ddi       = DdiId::None;
    DisplayModeKind modeKind  = DisplayModeKind::Unknown;
    uint8_t         bpc       = 8;
};

struct DdiState {
    DdiId  id            = DdiId::None;
    PhyId  phy           = PhyId::None;
    DpllId dpll          = DpllId::None;
    bool   available     = false;
    bool   bufferEnabled = false;
    bool   isEdp         = false;
};

// Models Tiger Lake-U Gen12 Display Engine topology, unit bindings, and constraints.
class IntelXeDisplayTopology {
public:
    static constexpr size_t kPipeCount       = 3; // Pipe A, B, C
    static constexpr size_t kTranscoderCount = 3; // Transcoder A, B, C
    static constexpr size_t kDdiCount        = 3; // DDI A, B, C

    IntelXeDisplayTopology() = default;

    void reset();
    void initTigerLakeDefaults();

    // Populate read-only state from captured MMIO & diagnostics snapshots.
    bool ingestReadOnlySnapshots(const DisplayEngineSnapshot &deSnap,
                                 const DisplayHardwareSnapshot &hwSnap);

    // Pure Tiger Lake-U hardware mapping & capability checks
    static PhyId defaultPhyForDdi(DdiId ddi);
    static bool isPlaneFormatSupported(PlaneKind kind, PixelFormatKind fmt);
    static bool checkCdclkSufficient(uint32_t pixelClockKhz, uint32_t cdclkKhz);

    // Topology binding & validation (software model; zero MMIO writes)
    bool bindEdpPath(PipeId pipe, TranscoderId transcoder, DdiId ddi, DpllId dpll);
    bool attachPrimarySurface(PipeId pipe, const SurfaceDesc &surface);
    bool configureCursorPlane(PipeId pipe, uint32_t width, uint32_t height,
                              uint64_t ggttOffset);

    const PipeState *pipe(PipeId id) const;
    const TranscoderState *transcoder(TranscoderId id) const;
    const DdiState *ddi(DdiId id) const;

    bool hasPowerAndClockPrereqs() const { return fPowerClockReady; }
    uint32_t cdclkKhz() const { return fCdclkKhz; }
    bool panelPowerOn() const { return fPanelPowerOn; }

private:
    PipeState *mutablePipe(PipeId id);
    TranscoderState *mutableTranscoder(TranscoderId id);
    DdiState *mutableDdi(DdiId id);

    PipeState       fPipes[kPipeCount] {};
    TranscoderState fTranscoders[kTranscoderCount] {};
    DdiState        fDdis[kDdiCount] {};
    uint32_t        fCdclkKhz        = 0;
    bool            fPanelPowerOn    = false;
    bool            fPowerClockReady = false;
    bool            fInitialized     = false;
};

} // namespace IntelXe
