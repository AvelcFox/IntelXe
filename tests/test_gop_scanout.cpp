#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "IntelXeFramebuffer/IntelXeGopScanout.hpp"
#include "IntelXeFramebuffer/IntelXeRegisters.hpp"

using namespace IntelXe;

namespace {

class MockGopMmio final : public IMmioAccessor {
public:
    bool writable          = true;
    uint32_t failWriteReg  = 0xFFFFFFFFU;
    bool dropSurfWrite      = false;
    bool stickSurfOnRestore = false;
    bool stickLiveOnRestore = false;
    bool dropTransAfterSwitch = false;

    // Exact live register values observed on HP 87FE (macOS Sequoia 15.8)
    uint32_t planeCtlA     = 0x84000008U;
    uint32_t planeStrideA  = 120U;
    uint32_t planeSizeA    = 0x0437077FU; // 1920x1080
    uint32_t planeSurfA    = 0x00000000U;
    uint32_t planeSurfLiveA = 0x00000000U;
    uint32_t transConfA    = 0xC0000024U;
    uint32_t ddiBufCtlA    = 0x80000003U;
    uint32_t writeCount    = 0;

    bool isWritable() const override { return writable; }

    bool read32(uint32_t offset, uint32_t &outValue) const override {
        switch (offset) {
            case Regs::kPlaneCtlA:      outValue = planeCtlA; return true;
            case Regs::kPlaneStrideA:   outValue = planeStrideA; return true;
            case Regs::kPlaneSizeA:     outValue = planeSizeA; return true;
            case Regs::kPlaneSurfA:     outValue = planeSurfA; return true;
            case Regs::kPlaneSurfLiveA: outValue = planeSurfLiveA; return true;
            case Regs::kTransConfA:     outValue = transConfA; return true;
            case Regs::kDdiBufCtlA:     outValue = ddiBufCtlA; return true;
            default:                    outValue = 0; return false;
        }
    }

    bool write32(uint32_t offset, uint32_t value) override {
        if (!writable || offset == failWriteReg) {
            return false;
        }
        ++writeCount;
        switch (offset) {
            case Regs::kPlaneSurfA:
                if (stickSurfOnRestore && value == 0U) {
                    return true; // Simulates surface failing to revert on readback
                }
                if (!dropSurfWrite) {
                    planeSurfA = value;
                    if (!(stickLiveOnRestore && value == 0U)) {
                        planeSurfLiveA = value;
                    }
                }
                if (dropTransAfterSwitch && value != 0U) {
                    transConfA = 0U;
                }
                return true;
            case Regs::kPlaneCtlA:    planeCtlA = value; return true;
            case Regs::kPlaneStrideA: planeStrideA = value; return true;
            case Regs::kPlaneSizeA:   planeSizeA = value; return true;
            case Regs::kTransConfA:   transConfA = value; return true;
            case Regs::kDdiBufCtlA:   ddiBufCtlA = value; return true;
            default:                  return false;
        }
    }
};

class MockGopGgtt final : public IGgttBackend {
public:
    static constexpr uint32_t kBase = 0x2000U; // 32 MB
    static constexpr uint32_t kLen  = 4096U;   // 16 MB window [0x2000..0x3000)

    uint64_t ptes[kLen] {};
    bool writable       = true;
    uint32_t failEntry  = 0xFFFFFFFFU;
    bool corruptRead    = false;

    bool isWritable() const override { return writable; }

    bool writePte(uint32_t entryIndex, uint64_t pteValue) override {
        if (!writable || entryIndex < kBase || (entryIndex - kBase) >= kLen) {
            return false;
        }
        if (pteValue != 0ULL && entryIndex == failEntry) {
            return false;
        }
        ptes[entryIndex - kBase] = pteValue;
        return true;
    }

    bool readPte(uint32_t entryIndex, uint64_t &outPte) const override {
        if (entryIndex < kBase || (entryIndex - kBase) >= kLen) {
            outPte = 0;
            return false;
        }
        outPte = ptes[entryIndex - kBase];
        if (corruptRead && outPte != 0ULL && entryIndex == kBase + 100U) {
            outPte |= (1ULL << 50); // Inject reserved bit corruption on readback
        }
        return true;
    }

    bool flushTlb() override { return writable; }
};

} // namespace

static void testCompatibilityAndGgttScan() {
    MockGopMmio mmio {};
    GopSavedState saved {};
    const char *reason = nullptr;
    assert(IntelXeGopScanout::verifyGopPipelineCompatible(mmio, saved, reason));
    assert(saved.valid && saved.planeCtlA == 0x84000008U && saved.planeSurfA == 0U);

    // Reject non-Linear or wrong stride
    mmio.planeCtlA |= (1U << 10);
    assert(!IntelXeGopScanout::verifyGopPipelineCompatible(mmio, saved, reason));
    mmio.planeCtlA = 0x84000008U;
    mmio.planeStrideA = 60U;
    assert(!IntelXeGopScanout::verifyGopPipelineCompatible(mmio, saved, reason));

    // GGTT scan skips occupied entries and treats invalid-bit (bit 0 == 0) non-zero PTEs as free
    MockGopGgtt ggtt {};
    ggtt.ptes[0] = 0x000000007C800001ULL;
    ggtt.ptes[1] = 0x000000007C801001ULL;
    ggtt.ptes[2] = 0x0000000000000002ULL; // Unmapped (valid bit 0 == 0)
    uint32_t startEntry = 0;
    assert(IntelXeGopScanout::findFreeGgttRange(ggtt, 2025U, 0x2000U, 0x3000U, 0U, startEntry));
    assert(startEntry == 0x2002U);

    // Exhausted GGTT fails
    assert(!IntelXeGopScanout::findFreeGgttRange(ggtt, 5000U, 0x2000U, 0x3000U, 0U, startEntry));

    // Upper aperture (>= 0x8000) non-canonical DRAM-garbage PTEs (bits 63:46 != 0) are usable,
    // while valid-looking PTEs (bits 63:46 == 0, bit 0 == 1) are never overwritten.
    class UpperMockGgtt final : public IGgttBackend {
    public:
        uint64_t ptes[MockGopGgtt::kLen] {};
        bool isWritable() const override { return true; }
        bool writePte(uint32_t, uint64_t) override { return true; }
        bool readPte(uint32_t entryIndex, uint64_t &outPte) const override {
            if (entryIndex < 0x8000U || (entryIndex - 0x8000U) >= MockGopGgtt::kLen) {
                return false;
            }
            outPte = ptes[entryIndex - 0x8000U];
            return true;
        }
        bool flushTlb() override { return true; }
    } upperGarbageGgtt;
    for (size_t i = 0; i < MockGopGgtt::kLen; ++i) {
        upperGarbageGgtt.ptes[i] = 0xE78E0426085566B9ULL; // random DRAM garbage (bits 63:46 != 0)
    }
    upperGarbageGgtt.ptes[0] = 0x000000007C800001ULL; // valid-looking entry at 0x8000 must be skipped
    assert(IntelXeGopScanout::findFreeGgttRange(upperGarbageGgtt, 2025U, 0x8000U, 0x9000U, 0U, startEntry));
    assert(startEntry == 0x8001U);

    // Pass 3: GSM DRAM garbage with isolated valid-looking words (< 4 consecutive) every 512 entries
    // still yields a free range in the upper aperture, while a real 8-entry valid block is rejected.
    for (size_t i = 0; i < MockGopGgtt::kLen; ++i) {
        upperGarbageGgtt.ptes[i] = ((i % 512U) == 100U)
                                       ? 0x000000007C800001ULL
                                       : 0x468100021D248439ULL;
    }
    assert(IntelXeGopScanout::findFreeGgttRange(upperGarbageGgtt, 2025U, 0x8000U, 0x9000U, 0U, startEntry));
    assert(startEntry >= 0x8000U && (startEntry + 2025U) <= 0x9000U);

    // Contiguous valid block (> 4 consecutive valid PTEs) must NOT be overwritten by Pass 3
    for (size_t i = 0; i < MockGopGgtt::kLen; ++i) {
        upperGarbageGgtt.ptes[i] = 0x000000007C800001ULL;
    }
    assert(!IntelXeGopScanout::findFreeGgttRange(upperGarbageGgtt, 2025U, 0x8000U, 0x9000U, 0U, startEntry));

    printf("[PASS] 1. GOP pipeline compatibility & GGTT free range scan\n");
}

static void testHappyPathAndMinimalSwitch() {
    MockGopMmio mmio {};
    MockGopGgtt ggttBackend {};
    ggttBackend.ptes[0] = 0x000000007C800001ULL; // Occupied entry at 0x2000

    IntelXeGGTT ggtt {};
    assert(ggtt.initialize(kGgttMaxApertureBytes, 32ULL * 1024ULL * 1024ULL,
                           kExpectedGmadrSize, &ggttBackend));
    IntelXeMemoryManager mm {};
    assert(mm.initialize(kDefaultGraphicsBudgetBytes, &ggtt));
    IntelXeSurfaceManager sm {};
    assert(sm.initialize(&mm));

    IntelXeGopScanout scanout {};
    assert(scanout.activateDiagnosticScanout(mmio, ggttBackend, mm, sm, 0x2000U, 0x3000U));

    const auto &res = scanout.result();
    assert(res.compatible && res.ggttRangeFound && res.pteVerified);
    assert(res.surfaceSwitched && res.postCheckOk);
    assert(res.ggttStartEntry == 0x2001U && res.ggttPageCount == 2025U);
    assert(mmio.planeSurfA == static_cast<uint32_t>(res.newGgttOffset));

    // ONLY PLANE_SURF_A was written! All other GOP registers untouched!
    assert(mmio.writeCount == 1U);
    assert(mmio.planeCtlA == 0x84000008U && mmio.planeStrideA == 120U);
    assert(mmio.transConfA == 0xC0000024U && mmio.ddiBufCtlA == 0x80000003U);

    // Verify mapped PTEs
    const DecodedGgttPte dec = IntelXeGGTT::decodePte(ggttBackend.ptes[1]);
    assert(dec.valid && dec.patIndex == 0 && !dec.hasReservedSet);

    // Restore & cleanup
    assert(scanout.restoreAndCleanup(mmio, ggttBackend, sm));
    assert(scanout.result().restored && scanout.result().resourcesFreed);
    assert(mmio.planeSurfA == 0U);
    assert(ggttBackend.ptes[1] == 0ULL);
    assert(ggttBackend.ptes[0] == 0x000000007C800001ULL); // Pre-existing entry untouched!
    assert(sm.activeSurfaceCount() == 0 && mm.allocatedBytes() == 0);

    printf("[PASS] 2. Minimal PLANE_SURF_A scanout switch, PTE verify & safe restore\n");
}

static void testFailureAndLifetimeProtection() {
    MockGopMmio mmio {};
    MockGopGgtt ggttBackend {};
    IntelXeGGTT ggtt {};
    assert(ggtt.initialize(kGgttMaxApertureBytes, 32ULL * 1024ULL * 1024ULL,
                           kExpectedGmadrSize, &ggttBackend));
    IntelXeMemoryManager mm {};
    assert(mm.initialize(kDefaultGraphicsBudgetBytes, &ggtt));
    IntelXeSurfaceManager sm {};
    assert(sm.initialize(&mm));

    IntelXeGopScanout scanout {};

    // 1. Failure during PTE write -> rolls back PTEs, never writes PLANE_SURF_A
    ggttBackend.failEntry = 0x2000U + 10U;
    assert(!scanout.activateDiagnosticScanout(mmio, ggttBackend, mm, sm, 0x2000U, 0x3000U));
    assert(mmio.writeCount == 0U && ggttBackend.ptes[0] == 0ULL && mm.allocatedBytes() == 0);

    // 2. PTE readback corruption -> rolls back all PTEs, never writes PLANE_SURF_A
    ggttBackend.failEntry   = 0xFFFFFFFFU;
    ggttBackend.corruptRead = true;
    assert(!scanout.activateDiagnosticScanout(mmio, ggttBackend, mm, sm, 0x2000U, 0x3000U));
    assert(mmio.writeCount == 0U && ggttBackend.ptes[0] == 0ULL && mm.allocatedBytes() == 0);

    // 3. Post-switch check failure -> auto-restores PLANE_SURF_A and cleans up
    ggttBackend.corruptRead       = false;
    mmio.dropTransAfterSwitch     = true;
    assert(!scanout.activateDiagnosticScanout(mmio, ggttBackend, mm, sm, 0x2000U, 0x3000U));
    assert(scanout.result().restored && scanout.result().resourcesFreed);
    assert(mmio.planeSurfA == 0U && mm.allocatedBytes() == 0);

    // 4. Unconfirmed restore MUST NOT free memory or unmap GGTT!
    mmio.dropTransAfterSwitch = false;
    mmio.transConfA           = 0xC0000024U;
    assert(scanout.activateDiagnosticScanout(mmio, ggttBackend, mm, sm, 0x2000U, 0x3000U));
    mmio.stickSurfOnRestore = true;
    assert(!scanout.restoreAndCleanup(mmio, ggttBackend, sm));
    assert(!scanout.result().restored && !scanout.result().resourcesFreed);
    assert(sm.activeSurfaceCount() == 1 && mm.allocatedBytes() > 0);
    assert(ggttBackend.ptes[0] != 0ULL);

    // Once restore becomes confirmed, test PLANE_SURFLIVE_A lagging before VBlank
    mmio.stickSurfOnRestore = false;
    mmio.stickLiveOnRestore = true;
    assert(!scanout.restoreAndCleanup(mmio, ggttBackend, sm));
    assert(!scanout.result().restored && !scanout.result().resourcesFreed);
    assert(sm.activeSurfaceCount() == 1 && mm.allocatedBytes() > 0);

    // Once PLANE_SURFLIVE_A catches up at VBlank, cleanup succeeds
    mmio.stickLiveOnRestore = false;
    mmio.planeSurfLiveA     = 0U;
    assert(scanout.restoreAndCleanup(mmio, ggttBackend, sm));
    assert(scanout.result().restored && scanout.result().resourcesFreed);
    assert(sm.activeSurfaceCount() == 0 && mm.allocatedBytes() == 0);

    printf("[PASS] 3. Mapping failure, scanout failure, rollback & memory lifetime protection\n");
}

int main() {
    testCompatibilityAndGgttScan();
    testHappyPathAndMinimalSwitch();
    testFailureAndLifetimeProtection();
    printf("All GOP-Preserving First Hardware Scanout tests passed.\n");
    return 0;
}
