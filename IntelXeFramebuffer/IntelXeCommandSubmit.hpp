#pragma once

#include <stdint.h>
#include "IntelXeMMIO.hpp"
#include "IntelXeGGTT.hpp"
#include "IntelXeMemoryManager.hpp"

namespace IntelXe {

struct BcsSubmitResult {
    bool     submitted      = false;
    bool     headAdvanced   = false;
    bool     fenceOk        = false;
    uint32_t tailWritten    = 0;
    uint32_t headBefore     = 0;
    uint32_t headAfter      = 0;
    uint32_t bcsActhd       = 0;
    uint32_t bcsCtlAfter    = 0;
    uint32_t bcsMiModeAfter = 0;
    uint32_t ringModeAfter  = 0;
    uint32_t execlistStatLo = 0;
    uint32_t execlistStatHi = 0;
    uint32_t scratch0       = 0;
    uint32_t scratch1       = 0;
    const char *failureReason = nullptr;
};

// Stage H: Minimal BCS0 Ring Buffer Command Submission test (MI_STORE_DATA_IMM + XY_COLOR_BLT).
class IntelXeCommandSubmit {
public:
    static constexpr uint32_t kFenceMagic0 = 0x1337C0DEU;
    static constexpr uint32_t kFenceMagic1 = 0xCAFEBABEU;
    static constexpr uint32_t kPollTries   = 500U; // ~50 ms at 100 us/step

    // Allocates HWSP + Ring + Scratch in GGTT, submits MI_STORE_DATA_IMM + optional 2D solid rect
    // blit into fbGgttOffset (if non-zero), polls completion, and cleans up safely.
    static bool runBcsSmokeTest(IMmioAccessor &mmio,
                                IGgttBackend &ggttBackend,
                                IntelXeMemoryManager &memMgr,
                                uint32_t ggttBaseEntry,
                                uint64_t fbGgttOffset,
                                uint32_t fbStrideBytes,
                                BcsSubmitResult &outResult);
};

} // namespace IntelXe
