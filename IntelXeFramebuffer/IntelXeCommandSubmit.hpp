#pragma once

#include <stdint.h>
#include "IntelXeMMIO.hpp"
#include "IntelXeGGTT.hpp"
#include "IntelXeMemoryManager.hpp"
#include "IntelXePPGTT.hpp"
#include "../Shared/IntelXeTypes.hpp"

#ifdef KERNEL
#include <IOKit/IOLocks.h>
#endif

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
    bool     doubleBuffered = false;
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

struct RcsSubmitResult {
    bool     submitted      = false;
    bool     headAdvanced   = false;
    bool     fenceOk        = false;
    uint32_t tailWritten    = 0;
    uint32_t headAfter      = 0;
    uint32_t ringModeAfter  = 0;
    uint32_t execlistStatLo = 0;
    uint32_t execlistStatHi = 0;
    uint32_t scratch0       = 0;
    uint32_t scratch1       = 0;
    uint64_t gpuStartNs     = 0;
    uint64_t gpuEndNs       = 0;
    const char *failureReason = nullptr;
};

struct RcsTransactionInput {
    const void     *surfaceState    = nullptr;
    uint32_t        surfaceSize     = 0;
    const void     *dynamicState    = nullptr;
    uint32_t        dynamicSize     = 0;
    const void     *instructionData = nullptr;
    uint32_t        instructionSize = 0;
    const void     *generalState    = nullptr;
    uint32_t        generalSize     = 0;
    const uint32_t *commands        = nullptr;
    uint32_t        commandDwords   = 0;
    bool            patchSba        = true;
};

// Stage H / Full Driver: Thread-safe BCS0 + RCS0/GPGPU Execlists GPU Context,
// 16 MB State & Batch PPGTT Arena, and 48-bit 4-level PPGTT (4 GB VA, 4 KB granularity).
class IntelXeCommandSubmit {
public:
    static constexpr uint32_t kFenceMagic0         = 0x1337C0DEU;
    static constexpr uint32_t kFenceMagic1         = 0xCAFEBABEU;
    static constexpr uint32_t kRcsMagic0           = 0x3D3D0001U;
    static constexpr uint32_t kRcsMagic1           = 0x3D3D3D3DU;
    static constexpr uint32_t kPollTries           = 500U;
    static constexpr uint64_t kArenaBaseVa         = 0x0000000001000000ULL; // 16 MB Arena [16 MB .. 32 MB)
    static constexpr uint32_t kArenaChunkCount     = 16U;
    static constexpr uint32_t kArenaChunkBytes     = 1024U * 1024U;
    static constexpr uint32_t kArenaTotalBytes     = kArenaChunkCount * kArenaChunkBytes;
    static constexpr uint32_t kMaxSectionBytes     = 65536U;                // 64 KB max per state/ISA section
    static constexpr uint32_t kMaxBatchBytes       = 262144U;               // 256 KB max command batch
    static constexpr uint64_t kFbPpgttVa           = 0x0000000008000000ULL; // Front FB: 128 MB
    static constexpr uint64_t kBackFbPpgttVa       = 0x0000000009000000ULL; // Back FB:  144 MB
    static constexpr uint64_t kRcsStateHeapPpgttVa = 0x0000000003000000ULL; // Legacy 64 KB 3D State Heap at 48 MB
    static constexpr uint32_t kRcsStateHeapPages   = 16U;
    static constexpr uint32_t kRcsStateHeapBytes   = kRcsStateHeapPages * 4096U;
    static constexpr uint32_t kMaxUserSurfaces     = 1024U;                 // Up to 1024 concurrent dynamic mappings
    static constexpr uint32_t kMaxUserSurfacePages = 32768U;                // 128 MB max per mapped surface
    static constexpr uint32_t kRingPages           = 4U;  // 16 KB Ring Buffer
    static constexpr uint32_t kMaxBatchRects       = 500U;
    static constexpr uint32_t kRcsLrcaPages        = 14U; // Gen12 Tiger Lake RCS0 LRCA = 14 pages (56 KB)
    static constexpr uint32_t kContextPages        = 1U + kRingPages + 1U + 2U + kRcsLrcaPages; // 22 pages

    IntelXeCommandSubmit() = default;
    ~IntelXeCommandSubmit() = default;

    IntelXeCommandSubmit(const IntelXeCommandSubmit &) = delete;
    IntelXeCommandSubmit &operator=(const IntelXeCommandSubmit &) = delete;

    bool initialize(IMmioAccessor *mmio,
                    IGgttBackend *ggttBackend,
                    IntelXeMemoryManager *memMgr,
                    uint32_t ggttBaseEntry,
                    uint32_t frontGgttOffset,
                    uint32_t fbMemObjId,
                    uint32_t fbPageCount,
                    uint32_t fbStrideBytes);

    void shutdown();

    bool isInitialized() const { return fInitialized; }
    bool isDoubleBuffered() const { return fDoubleBuffered; }
    bool isGpuBusy() const { return fGpuMayBeActive; }
    uint32_t activeScanoutGgttOffset() const { return fShowingBack ? fBackGgttOffset : fFrontGgttOffset; }
    uint64_t completedSubmits() const { return fSubmitSeq; }

    bool submitBlitBatch(const XeBlitRect *rects, uint32_t count,
                         bool flipAfterSubmit = false,
                         BcsSubmitResult *outResult = nullptr);

    // Executes a validated Gen12 BCS0 command stream (XY_FAST_COPY_BLT / XY_FAST_COLOR_BLT)
    bool submitBcsCommandBatch(const uint32_t *dwords, uint32_t dwordCount,
                               BcsSubmitResult *outResult = nullptr);

    bool runRcsSmokeTest(RcsSubmitResult &outResult);

    bool submitRcsBatch(const uint32_t *dwords, uint32_t dwordCount,
                        RcsSubmitResult *outResult = nullptr);

    // Atomic per-submission Arena transaction: copies state/ISA/commands into an isolated
    // 16 MB PPGTT Arena slice, patches STATE_BASE_ADDRESS, validates, and runs via PPGTT BB_START.
    bool submitRcsTransaction(const RcsTransactionInput &tx,
                              RcsSubmitResult *outResult = nullptr);

    bool uploadRcsStateHeap(uint32_t byteOffset, const void *data, uint32_t byteSize);

    bool mapUserSurfacePages(const uint64_t *physAddrs, uint32_t pageCount,
                             uint32_t &outSlot, uint64_t &outGpuVa,
                             PpgttCachePolicy policy = PpgttCachePolicy::Uncached);
    bool unmapUserSurface(uint32_t slot);
    uint32_t mappedUserSurfaceCount() const;

    IntelXePPGTT &ppgtt() { return fPpgtt; }
    uint64_t completedRcsSubmits() const { return fRcsSubmitSeq; }
    uint64_t rcsStateHeapPpgttVa() const { return fRcsHeapMemId != 0 ? kRcsStateHeapPpgttVa : 0ULL; }
    uint32_t rcsStateHeapSize() const { return fRcsHeapMemId != 0 ? kRcsStateHeapBytes : 0U; }
    uint64_t frontFbPpgttVa() const { return fInitialized ? kFbPpgttVa : 0ULL; }
    uint64_t backFbPpgttVa() const { return fDoubleBuffered ? kBackFbPpgttVa : 0ULL; }
    uint64_t arenaBasePpgttVa() const { return fArenaReady ? kArenaBaseVa : 0ULL; }

private:
    struct UserSurfaceSlot {
        uint64_t gpuVa     = 0ULL;
        uint32_t pageCount = 0U;
        bool     mapped    = false;
        bool     inUse     = false;
    };

    IMmioAccessor        *fMmio            = nullptr;
    IGgttBackend         *fGgtt            = nullptr;
    IntelXeMemoryManager *fMemMgr          = nullptr;
    IntelXePPGTT          fPpgtt {};
    uint32_t              fMemId           = 0;
    uint32_t              fRcsHeapMemId    = 0;
    uint32_t              fArenaChunkMemIds[kArenaChunkCount] {};
    uint32_t              fArenaCursor     = 0;
    bool                  fArenaReady      = false;
    uint32_t              fGgttBaseEntry   = 0;
    uint32_t              fFrontGgttOffset = 0;
    uint32_t              fBackMemId       = 0;
    uint32_t              fBackGgttEntry   = 0;
    uint32_t              fBackGgttOffset  = 0;
    uint32_t              fFbMemObjId      = 0;
    uint32_t              fFbPageCount     = 0;
    uint32_t              fFbStrideBytes   = 0;
    uint32_t              fSubmitSeq       = 0;
    uint32_t              fRcsSubmitSeq    = 0;
    UserSurfaceSlot      *fUserSurfaces    = nullptr;
    bool                  fPpgttTlbDirty   = false;
    bool                  fDoubleBuffered  = false;
    bool                  fShowingBack     = false;
    bool                  fGpuMayBeActive  = false;
    bool                  fMocsInitialized = false;
    bool                  fUseInlineRingFallback = false;
    bool                  fInitialized     = false;
#ifdef KERNEL
    IOLock               *fSubmitLock      = nullptr;
#endif

    void lockSubmit() const;
    void unlockSubmit() const;
    bool initializeRcsMocs();
    bool invalidateGpuTlbs();
    bool writeArenaBytes(uint32_t arenaOffset, const void *data, uint32_t size);
    bool flushArenaRange(uint32_t arenaOffset, uint32_t size);
    bool executeRcsBatchBuffer(uint64_t batchGpuVa, const uint32_t *inlineFallbackDwords,
                               uint32_t inlineFallbackDwordCount, RcsSubmitResult *outResult);
    bool executeBcsBatchBuffer(uint64_t batchGpuVa, BcsSubmitResult *outResult);
    void resetRcsEngineOnTimeout(RcsSubmitResult &res, uint32_t tailBytes);
    void resetBcsEngineOnTimeout(BcsSubmitResult &res);
};

} // namespace IntelXe
