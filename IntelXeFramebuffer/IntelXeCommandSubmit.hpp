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
    uint32_t centerPixel    = 0;
    bool     ppgttMapped    = false;
    const char *failureReason = nullptr;
};

// Stage H: Minimal BCS0 Gen12 Execlists Command Submission test (48-bit PPGTT + XY_COLOR_BLT).
class IntelXeCommandSubmit {
public:
    static constexpr uint32_t kFenceMagic0 = 0x1337C0DEU;
    static constexpr uint32_t kFenceMagic1 = 0xCAFEBABEU;
    static constexpr uint32_t kPollTries   = 500U; // ~50 ms at 100 us/step
    static constexpr uint64_t kFbPpgttVa   = 0x0000000008000000ULL; // 128 MB (2 MB aligned)

    // Allocates HWSP + Ring + Scratch + LRCA + 48-bit PPGTT, submits MI_STORE_DATA_IMM +
    // XY_COLOR_BLT (solid orange rect at center of FB via PPGTT) + MI_FLUSH_DW, and cleans up.
    static bool runBcsSmokeTest(IMmioAccessor &mmio,
                                IGgttBackend &ggttBackend,
                                IntelXeMemoryManager &memMgr,
                                uint32_t ggttBaseEntry,
                                uint32_t fbMemObjId,
                                uint32_t fbPageCount,
                                uint32_t fbStrideBytes,
                                BcsSubmitResult &outResult);
};

} // namespace IntelXe
