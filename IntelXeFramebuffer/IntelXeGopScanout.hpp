#pragma once

#include <stdint.h>
#include <stddef.h>
#include "IntelXeMMIO.hpp"
#include "IntelXeGGTT.hpp"
#include "IntelXeMemoryManager.hpp"
#include "IntelXeSurfaceManager.hpp"

namespace IntelXe {

struct GopSavedState {
    uint32_t planeCtlA     = 0;
    uint32_t planeStrideA  = 0;
    uint32_t planeSizeA    = 0;
    uint32_t planeSurfA    = 0;
    uint32_t transConfA    = 0;
    uint32_t ddiBufCtlA    = 0;
    bool     valid         = false;
};

struct GopScanoutResult {
    bool        compatible       = false;
    bool        ggttRangeFound   = false;
    bool        pteVerified      = false;
    bool        surfaceSwitched  = false;
    bool        postCheckOk      = false;
    bool        restored         = false;
    bool        resourcesFreed   = false;
    uint32_t    ggttStartEntry   = 0;
    uint32_t    ggttPageCount    = 0;
    uint64_t    newGgttOffset    = kInvalidGgttOffset;
    uint32_t    ggttInvalidRunMax = 0;
    uint32_t    ggttReadErrors   = 0;
    uint64_t    ggttSample2000   = 0;
    uint64_t    ggttSample4000   = 0;
    uint64_t    ggttSample8000   = 0;
    uint64_t    ggttSampleC000   = 0;
    uint64_t    ggttSampleF000   = 0;
    uint64_t    ggttSample10000  = 0;
    uint32_t    ggttSameRunMax   = 0;
    uint64_t    ggttSameRunPte   = 0;
    const char *failureReason    = nullptr;
};

// Minimal, GOP-preserving First Hardware Scanout controller for Tiger Lake Gen12.
// Never re-initializes PLL, PHY, DDI, Transcoder, Pipe, AUX, or Link Training.
// Strictly opt-in; never frees memory/GGTT unless PLANE_SURF_A restoration is verified.
class IntelXeGopScanout {
public:
    static constexpr uint32_t kDefaultSearchStartEntry = 0x2000U;  // 32 MB GGTT offset
    static constexpr uint32_t kDefaultSearchEndEntry   = 0x40000U; // 1 GB GGTT (32-bit PLANE_SURF_A safe)
    static constexpr uint32_t kMaxRestorePollTries     = 64U;

    IntelXeGopScanout() = default;
    ~IntelXeGopScanout() = default;

    IntelXeGopScanout(const IntelXeGopScanout &) = delete;
    IntelXeGopScanout &operator=(const IntelXeGopScanout &) = delete;

    // 1. Read-only check that active UEFI GOP pipeline matches 1920x1080 XRGB8888 Linear.
    static bool verifyGopPipelineCompatible(const IMmioAccessor &mmio, GopSavedState &outSaved,
                                            const char *&outReason);

    // 2. Scan GGTT PTEs for a contiguous unmapped (PTE == 0) region outside GOP.
    static bool findFreeGgttRange(const IGgttBackend &ggttBackend, uint32_t pageCount,
                                  uint32_t searchStartEntry, uint32_t searchEndEntry,
                                  uint32_t gopSurfEntry, uint32_t &outStartEntry);

    // 3. Execute scanout switch (alloc -> copy GOP or pattern -> GGTT map & verify -> PLANE_SURF_A).
    bool activateDiagnosticScanout(IMmioAccessor &mmio, IGgttBackend &ggttBackend,
                                   IntelXeMemoryManager &memMgr, IntelXeSurfaceManager &surfMgr,
                                   uint32_t searchStartEntry = kDefaultSearchStartEntry,
                                   uint32_t searchEndEntry   = kDefaultSearchEndEntry,
                                   bool drawDiagPattern      = true);

    // 4. Restore original PLANE_SURF_A, verify restoration, and only then release GGTT/memory.
    bool restoreAndCleanup(IMmioAccessor &mmio, IGgttBackend &ggttBackend,
                           IntelXeSurfaceManager &surfMgr);

    const GopSavedState &savedState() const { return fSaved; }
    const GopScanoutResult &result() const { return fResult; }
    uint32_t activeSurfaceId() const { return fSurfaceId; }

private:
    bool mapAndVerifyPtes(IGgttBackend &ggttBackend, uint32_t startEntry,
                          const IntelXeMemoryManager &memMgr, uint32_t memObjId,
                          uint32_t pageCount);
    bool rollbackPtes(IGgttBackend &ggttBackend, uint32_t startEntry, uint32_t count);

    GopSavedState    fSaved {};
    GopScanoutResult fResult {};
    uint32_t         fSurfaceId = 0;
    bool             fPtesWritten = false;
    bool             fSurfSwitched = false;
};

} // namespace IntelXe
