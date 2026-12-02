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
    const char *failureReason = nullptr;
};

// Stage H: Persistent BCS0/RCS0 Gen12 Execlists GPU Context + 48-bit PPGTT + Double Buffering.
class IntelXeCommandSubmit {
public:
    static constexpr uint32_t kFenceMagic0    = 0x1337C0DEU;
    static constexpr uint32_t kFenceMagic1    = 0xCAFEBABEU;
    static constexpr uint32_t kRcsMagic0      = 0x3D3D0001U;
    static constexpr uint32_t kRcsMagic1      = 0x3D3D3D3DU;
    static constexpr uint32_t kPollTries      = 500U;
    static constexpr uint64_t kFbPpgttVa           = 0x0000000008000000ULL; // Front FB: 128 MB
    static constexpr uint64_t kBackFbPpgttVa       = 0x0000000009000000ULL; // Back FB:  144 MB
    static constexpr uint64_t kRcsStateHeapPpgttVa = 0x0000000003000000ULL; // Stage M: 48 MB (64 KB 3D State & EU ISA Heap)
    static constexpr uint32_t kRcsStateHeapPages   = 16U;                   // 64 KB
    static constexpr uint32_t kRcsStateHeapBytes   = kRcsStateHeapPages * 4096U;
    static constexpr uint64_t kUserSurfaceBaseVa   = 0x0000000010000000ULL; // Stage N.1: 256 MB base for IOSurface/MTLTexture PPGTT mappings
    static constexpr uint32_t kMaxUserSurfaces     = 8U;                    // Eight 16 MB user-surface slots use 64 of the 128 available PT pages
    static constexpr uint32_t kUserSurfaceStride   = 0x01000000U;           // 16 MB per slot (4096 pages, 8 PT pages)
    static constexpr uint32_t kMaxUserSurfacePages = 4096U;                 // 16 MB max per mapped surface
    static_assert(kMaxUserSurfaces * ((kMaxUserSurfacePages + 511U) / 512U) + 16U
                  <= IntelXePPGTT::kMaxPtPages,
                  "PPGTT must cover all user surfaces plus framebuffer and state-heap mappings");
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
    uint32_t activeScanoutGgttOffset() const { return fShowingBack ? fBackGgttOffset : fFrontGgttOffset; }
    uint64_t completedSubmits() const { return fSubmitSeq; }

    // Submits a batch of hardware XY_COLOR_BLT rects to BCS0; if flipAfterSubmit=true and double
    // buffering is active, renders to the offscreen Back Buffer and performs a VSync Page Flip.
    bool submitBlitBatch(const XeBlitRect *rects, uint32_t count,
                         bool flipAfterSubmit = false,
                         BcsSubmitResult *outResult = nullptr);

    // Stage H.5: Submits MI_STORE_DATA_IMM + PIPE_CONTROL fence to 3D Render Engine (RCS0).
    bool runRcsSmokeTest(RcsSubmitResult &outResult);

    // Stage L.1: Submits a validated Gen12 3D command batch inline to the RCS0 Execlists ring
    // followed by MI_STORE_DATA_IMM + PIPE_CONTROL hardware fence completion.
    bool submitRcsBatch(const uint32_t *dwords, uint32_t dwordCount,
                        RcsSubmitResult *outResult = nullptr);

    // Stage M.1: Uploads 3D state tables (RENDER_SURFACE_STATE, SF_CLIP_VIEWPORT, BLEND_STATE)
    // and Gen12 EU ISA binaries into the 64 KB 48-bit PPGTT State Heap at kRcsStateHeapPpgttVa.
    bool uploadRcsStateHeap(uint32_t byteOffset, const void *data, uint32_t byteSize);

    // Stage N.1: Maps/unmaps userspace IOSurface / MTLTexture physical pages into 48-bit PPGTT.
    bool mapUserSurfacePages(const uint64_t *physAddrs, uint32_t pageCount,
                             uint32_t &outSlot, uint64_t &outGpuVa);
    bool unmapUserSurface(uint32_t slot);
    uint32_t mappedUserSurfaceCount() const;

    uint64_t completedRcsSubmits() const { return fRcsSubmitSeq; }
    uint64_t rcsStateHeapPpgttVa() const { return fRcsHeapMemId != 0 ? kRcsStateHeapPpgttVa : 0ULL; }
    uint32_t rcsStateHeapSize() const { return fRcsHeapMemId != 0 ? kRcsStateHeapBytes : 0U; }
    uint64_t frontFbPpgttVa() const { return fInitialized ? kFbPpgttVa : 0ULL; }
    uint64_t backFbPpgttVa() const { return fDoubleBuffered ? kBackFbPpgttVa : 0ULL; }

private:
    IMmioAccessor        *fMmio            = nullptr;
    IGgttBackend         *fGgtt            = nullptr;
    IntelXeMemoryManager *fMemMgr          = nullptr;
    IntelXePPGTT          fPpgtt {};
    uint32_t              fMemId           = 0;
    uint32_t              fRcsHeapMemId    = 0;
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
    uint32_t              fUserSurfPages[kMaxUserSurfaces] {};
    bool                  fUserSurfMapped[kMaxUserSurfaces] {};
    bool                  fPpgttTlbDirty   = false;
    bool                  fDoubleBuffered  = false;
    bool                  fShowingBack     = false;
    bool                  fGpuMayBeActive  = false;
    bool                  fMocsInitialized = false;
    bool                  fInitialized     = false;

    bool initializeRcsMocs();
    bool invalidateGpuTlbs();
};

} // namespace IntelXe
