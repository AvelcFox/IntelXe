#pragma once

#include <stdint.h>
#include "IntelXeMMIO.hpp"
#include "IntelXeGGTT.hpp"
#include "IntelXeMemoryManager.hpp"
#include "IntelXePPGTT.hpp"

namespace IntelXe {

struct XeBlitRect {
    uint16_t x1;
    uint16_t y1;
    uint16_t x2;
    uint16_t y2;
    uint32_t color; // XRGB8888
};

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

// Stage H: Persistent BCS0 Gen12 Execlists GPU Context + 48-bit PPGTT.
// Supports fast multi-rect 2D hardware blit batches (up to 512 rects per submit at 60 FPS).
class IntelXeCommandSubmit {
public:
    static constexpr uint32_t kFenceMagic0    = 0x1337C0DEU;
    static constexpr uint32_t kFenceMagic1    = 0xCAFEBABEU;
    static constexpr uint32_t kPollTries      = 500U; // ~50 ms at 100 us/step
    static constexpr uint64_t kFbPpgttVa      = 0x0000000008000000ULL; // 128 MB (2 MB aligned)
    static constexpr uint32_t kRingPages      = 4U;  // 16 KB Ring Buffer (4096 DWORDS)
    static constexpr uint32_t kMaxBatchRects  = 500U;
    static constexpr uint32_t kContextPages   = 1U + kRingPages + 1U + 2U; // HWSP + 4*Ring + Scratch + 2*LRCA = 8 pages

    IntelXeCommandSubmit() = default;
    ~IntelXeCommandSubmit() = default;

    IntelXeCommandSubmit(const IntelXeCommandSubmit &) = delete;
    IntelXeCommandSubmit &operator=(const IntelXeCommandSubmit &) = delete;

    // Initializes persistent 48-bit PPGTT + GGTT-mapped HWSP/Ring/Scratch/LRCA for BCS0.
    bool initialize(IMmioAccessor *mmio,
                    IGgttBackend *ggttBackend,
                    IntelXeMemoryManager *memMgr,
                    uint32_t ggttBaseEntry,
                    uint32_t fbMemObjId,
                    uint32_t fbPageCount,
                    uint32_t fbStrideBytes);

    void shutdown();

    bool isInitialized() const { return fInitialized; }
    uint64_t completedSubmits() const { return fSubmitSeq; }

    // Submits a batch of hardware XY_COLOR_BLT rects to BCS0 via Gen12 Execlists and waits for fence.
    bool submitBlitBatch(const XeBlitRect *rects, uint32_t count, BcsSubmitResult *outResult = nullptr);

    // One-shot startup smoke test (wraps initialize + single orange rect blit + center pixel verify).
    static bool runBcsSmokeTest(IMmioAccessor &mmio,
                                IGgttBackend &ggttBackend,
                                IntelXeMemoryManager &memMgr,
                                uint32_t ggttBaseEntry,
                                uint32_t fbMemObjId,
                                uint32_t fbPageCount,
                                uint32_t fbStrideBytes,
                                BcsSubmitResult &outResult);

private:
    IMmioAccessor        *fMmio          = nullptr;
    IGgttBackend         *fGgtt          = nullptr;
    IntelXeMemoryManager *fMemMgr        = nullptr;
    IntelXePPGTT          fPpgtt {};
    uint32_t              fMemId         = 0;
    uint32_t              fGgttBaseEntry = 0;
    uint32_t              fFbMemObjId    = 0;
    uint32_t              fFbStrideBytes = 0;
    uint32_t              fSubmitSeq     = 0;
    bool                  fInitialized   = false;
};

} // namespace IntelXe
