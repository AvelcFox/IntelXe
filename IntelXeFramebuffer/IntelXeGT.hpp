#pragma once

#include <stdint.h>
#include "IntelXeMMIO.hpp"

namespace IntelXe {

struct GtDiscoveryInfo {
    bool     forcewakeGtOk      = false;
    bool     forcewakeRenderOk  = false;
    bool     rcsClockTicking    = false;
    bool     bcsClockTicking    = false;
    bool     rcsIdle            = false;
    bool     bcsIdle            = false;
    bool     bcsExeclistsMode   = false;
    uint32_t mirrorFuse3        = 0;
    uint32_t gtCoreStatus       = 0;
    uint32_t rcsTimestamp1      = 0;
    uint32_t rcsTimestamp2      = 0;
    uint32_t rcsTimestampDelta  = 0;
    uint32_t bcsTimestamp1      = 0;
    uint32_t bcsTimestamp2      = 0;
    uint32_t bcsTimestampDelta  = 0;
    uint32_t rcsMiMode          = 0;
    uint32_t rcsRingMode        = 0;
    uint32_t bcsMiMode          = 0;
    uint32_t bcsRingMode        = 0;
    uint32_t bcsRingHead        = 0;
    uint32_t bcsRingTail        = 0;
    uint32_t bcsRingCtl         = 0;
};

// Stage G: Tiger Lake (Gen12) GT Forcewake & Read-Only Engine Discovery (RCS0 / BCS0).
class IntelXeGT {
public:
    static constexpr uint32_t kForcewakePollTries = 500U; // ~50 ms max at 100 us/step

    static bool acquireForcewake(IMmioAccessor &mmio, uint32_t reqReg, uint32_t ackReg);
    static bool releaseForcewake(IMmioAccessor &mmio, uint32_t reqReg, uint32_t ackReg);

    // Acquires GT + Render forcewake, probes fuses/clocks/RCS0/BCS0 state, and releases forcewake.
    static bool probeGt(IMmioAccessor &mmio, GtDiscoveryInfo &outInfo);
};

} // namespace IntelXe
