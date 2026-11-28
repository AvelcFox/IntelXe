#include <assert.h>
#include <stdio.h>
#include <stdint.h>

#include "IntelXeFramebuffer/IntelXeGGTT.hpp"
#include "IntelXeFramebuffer/IntelXeMemoryManager.hpp"
#include "IntelXeFramebuffer/IntelXeSurfaceManager.hpp"
#include "IntelXeFramebuffer/IntelXeDisplayBackend.hpp"

using namespace IntelXe;

static void testGgttPteAndValidation() {
    uint64_t pte = 0;

    // 1. Valid 4 KB-aligned 39-bit physical address with Uncached policy
    assert(IntelXeGGTT::encodePte(0x0000000123456000ULL, GgttCachePolicy::Uncached, true, pte));
    assert((pte & kGgttPteValidBit) != 0);
    DecodedGgttPte dec = IntelXeGGTT::decodePte(pte);
    assert(dec.valid);
    assert(dec.physAddr == 0x0000000123456000ULL);
    assert(dec.patIndex == 0);
    assert(!dec.hasReservedSet);

    // 2. WriteCombine / WriteBack PAT encoding
    assert(IntelXeGGTT::encodePte(0x0000000200000000ULL, GgttCachePolicy::WriteBack, true, pte));
    dec = IntelXeGGTT::decodePte(pte);
    assert(dec.valid && dec.patIndex == 3 && !dec.hasReservedSet);

    // 3. Invalid / unmapped PTE
    assert(IntelXeGGTT::encodePte(0, GgttCachePolicy::Uncached, false, pte));
    assert(pte == 0);
    dec = IntelXeGGTT::decodePte(pte);
    assert(!dec.valid && dec.physAddr == 0 && !dec.hasReservedSet);

    // 4. Reject zero PA when valid=true, unaligned PA, and >39-bit PA
    assert(!IntelXeGGTT::encodePte(0, GgttCachePolicy::Uncached, true, pte));
    assert(!IntelXeGGTT::encodePte(0x1001ULL, GgttCachePolicy::Uncached, true, pte));
    assert(!IntelXeGGTT::encodePte(1ULL << 39, GgttCachePolicy::Uncached, true, pte));

    // 5. Reserved bits detection on decode
    const uint64_t dirtyPte = (0x0000000100000000ULL | kGgttPteValidBit | (1ULL << 2) | (1ULL << 50));
    dec = IntelXeGGTT::decodePte(dirtyPte);
    assert(dec.valid && dec.hasReservedSet);

    printf("[PASS] 1. GGTT PTE encode/decode, PA validation & reserved bits\n");
}

static void testGgttAllocatorAndMappings() {
    MockGgttBackend mock {};
    IntelXeGGTT ggtt {};

    // Invalid initialization args rejected
    assert(!ggtt.initialize(0, 0, kExpectedGmadrSize, &mock));
    assert(!ggtt.initialize(kGgttMaxApertureBytes + kGgttPageSize, 0, kExpectedGmadrSize, &mock));
    assert(!ggtt.initialize(16ULL * 1024ULL * 1024ULL, 0, kExpectedGmadrSize, nullptr));

    // Valid 16 MB test window, 4 KB reserved low, 8 MB GMADR window
    assert(ggtt.initialize(16ULL * 1024ULL * 1024ULL, kGgttPageSize,
                           8ULL * 1024ULL * 1024ULL, &mock));

    // Alignment & size validation
    GgttRange bad {};
    assert(!ggtt.allocateRange(0, kGgttPageSize, bad));
    assert(!ggtt.allocateRange(1000, kGgttPageSize, bad));          // non-page-aligned size
    assert(!ggtt.allocateRange(kGgttPageSize, 3000, bad));          // non-power-of-two align
    assert(!ggtt.allocateRange(kGgttPageSize, 1024, bad));          // align < 4 KB

    // Allocate two non-overlapping ranges with 64 KB alignment
    GgttRange r1 {}, r2 {};
    assert(ggtt.allocateRange(16384, 65536, r1));
    assert(r1.ggttOffset == 65536);
    assert(r1.pageCount == 4);
    assert(r1.inGmadr);
    assert(!r1.mapped);

    assert(ggtt.allocateRange(8192, 65536, r2));
    assert(r2.ggttOffset == 131072);
    assert(r2.ggttOffset >= r1.ggttOffset + r1.sizeBytes);
    assert(ggtt.activeAllocationCount() == 2);

    // Map r1 contiguous and verify PTEs in MockGgttBackend
    assert(ggtt.mapContiguous(r1.allocId, 0x100000000ULL, GgttCachePolicy::Uncached));
    assert(ggtt.findAllocation(r1.allocId)->mapped);
    uint64_t rawPte = 0;
    assert(mock.readPte(r1.startEntry + 2, rawPte));
    DecodedGgttPte dec = IntelXeGGTT::decodePte(rawPte);
    assert(dec.valid && dec.physAddr == 0x100002000ULL);
    assert(mock.flushCount() == 1);

    // Invalid mappings rejected
    assert(!ggtt.mapContiguous(r2.allocId, 0, GgttCachePolicy::Uncached));
    assert(!ggtt.mapContiguous(r2.allocId, 0x100000001ULL, GgttCachePolicy::Uncached));
    const uint64_t badPages[2] = {0x100010000ULL, 0ULL};
    assert(!ggtt.mapPages(r2.allocId, badPages, 2, GgttCachePolicy::Uncached));
    assert(!ggtt.mapPages(r2.allocId, badPages, 1, GgttCachePolicy::Uncached)); // count mismatch

    // Free r1, verify PTE cleared & double-free rejected, and new alloc reuses freed gap
    assert(ggtt.unmapAndFree(r1.allocId));
    assert(!ggtt.unmapAndFree(r1.allocId));
    assert(mock.readPte(r1.startEntry, rawPte) && rawPte == 0);

    GgttRange r3 {};
    assert(ggtt.allocateRange(16384, 65536, r3));
    assert(r3.ggttOffset == 65536);

    // Exhaustion check
    GgttRange huge {};
    assert(!ggtt.allocateRange(16ULL * 1024ULL * 1024ULL, kGgttPageSize, huge));

    // GMADR boundary check: allocate above 8 MB GMADR limit
    GgttRange highRange {};
    assert(ggtt.allocateRange(8ULL * 1024ULL * 1024ULL, 8ULL * 1024ULL * 1024ULL, highRange));
    assert(highRange.ggttOffset == 8ULL * 1024ULL * 1024ULL);
    assert(!highRange.inGmadr);

    // Hardware GGTT backend must remain strictly non-writable
    IntelXeHardwareGgttBackend hwBackend {};
    assert(!hwBackend.isWritable());
    assert(!hwBackend.writePte(0, 1));
    assert(!hwBackend.flushTlb());

    printf("[PASS] 2. GGTT allocator, collision, exhaustion, GMADR & read-only HW backend\n");
}

static void testMemoryManager() {
    MockGgttBackend mock {};
    IntelXeGGTT ggtt {};
    assert(ggtt.initialize(64ULL * 1024ULL * 1024ULL, kGgttPageSize,
                           32ULL * 1024ULL * 1024ULL, &mock));

    IntelXeMemoryManager mm {};
    uint32_t id = 0;

    // Uninitialized rejection
    assert(!mm.allocate(4096, 4096, MemoryUsage::Surface, MemFlags::CpuVisible, id));

    // Invalid budget rejected
    assert(!mm.initialize(0, &ggtt));

    // Initialize with 16 MB budget
    assert(mm.initialize(16ULL * 1024ULL * 1024ULL, &ggtt));
    assert(mm.allocatedBytes() == 0); // No huge upfront allocation

    // Overflow & invalid size/align rejected
    assert(!mm.allocate(0, 4096, MemoryUsage::Surface, MemFlags::None, id));
    assert(!mm.allocate(UINT64_MAX, 4096, MemoryUsage::Surface, MemFlags::None, id));
    assert(!mm.allocate(kMaxSingleAllocBytes + 4096, 4096, MemoryUsage::Surface, MemFlags::None, id));
    assert(!mm.allocate(4096, 3000, MemoryUsage::Surface, MemFlags::None, id));

    // Allocation failure simulation
    mm.setSimulateAllocFailure(true);
    assert(!mm.allocate(4096, 4096, MemoryUsage::Surface, MemFlags::CpuVisible, id));
    mm.setSimulateAllocFailure(false);

    // Allocate 8 MB object, retain, release, verify refCount & double-release protection
    uint32_t id1 = 0;
    assert(mm.allocate(8ULL * 1024ULL * 1024ULL, 4096, MemoryUsage::Framebuffer,
                       MemFlags::CpuVisible | MemFlags::GpuVisible | MemFlags::ScanoutEligible, id1));
    assert(mm.allocatedBytes() == 8ULL * 1024ULL * 1024ULL);
    const GpuMemoryObject *obj = mm.getObject(id1);
    assert(obj && obj->refCount == 1 && !obj->ggttMapped && obj->ggttOffset == kInvalidGgttOffset);

    assert(mm.retain(id1));
    assert(mm.getObject(id1)->refCount == 2);

    // Exceeding 16 MB budget rejected
    uint32_t idOver = 0;
    assert(!mm.allocate(9ULL * 1024ULL * 1024ULL, 4096, MemoryUsage::Surface, MemFlags::None, idOver));

    // Map to GGTT and verify separation of cpuPhysAddr vs ggttOffset
    assert(mm.mapToGgtt(id1, GgttCachePolicy::Uncached, 4096));
    obj = mm.getObject(id1);
    assert(obj && obj->ggttMapped && obj->ggttOffset != kInvalidGgttOffset);
    assert(obj->cpuPhysAddr != obj->ggttOffset);

    // First release decrements refCount to 1 (still alive)
    assert(mm.release(id1));
    assert(mm.getObject(id1) && mm.getObject(id1)->refCount == 1);

    // Second release frees object and GGTT range; third release fails (double-release)
    assert(mm.release(id1));
    assert(!mm.getObject(id1));
    assert(!mm.release(id1));
    assert(mm.allocatedBytes() == 0);
    assert(ggtt.allocatedBytes() == 0);

    printf("[PASS] 3. MemoryManager limits, refcounting, overflow, failure & double-release\n");
}

static void testSurfaceManagerAndIntegration() {
    MockGgttBackend mock {};
    IntelXeGGTT ggtt {};
    assert(ggtt.initialize(64ULL * 1024ULL * 1024ULL, kGgttPageSize,
                           32ULL * 1024ULL * 1024ULL, &mock));

    IntelXeMemoryManager mm {};
    assert(mm.initialize(64ULL * 1024ULL * 1024ULL, &ggtt));

    IntelXeSurfaceManager sm {};
    uint32_t surfId = 0;
    assert(!sm.createSurface({}, surfId)); // Uninitialized
    assert(sm.initialize(&mm));

    // Invalid dimensions & overflow
    SurfaceLayout badLayout {};
    assert(!IntelXeSurfaceManager::computeSurfaceLayout({0, 1080, PixelFormatKind::XRGB8888, TilingMode::Linear, true, true}, badLayout));
    assert(!IntelXeSurfaceManager::computeSurfaceLayout({20000, 1080, PixelFormatKind::XRGB8888, TilingMode::Linear, true, true}, badLayout));
    assert(!IntelXeSurfaceManager::computeSurfaceLayout({1920, 1080, PixelFormatKind::Unknown, TilingMode::Linear, true, true}, badLayout));

    // 1920x1080 XRGB8888 Linear layout check
    SurfaceLayout linearLayout {};
    assert(IntelXeSurfaceManager::computeSurfaceLayout(
        {1920, 1080, PixelFormatKind::XRGB8888, TilingMode::Linear, true, true}, linearLayout));
    assert(linearLayout.strideBytes == 7680);
    assert(linearLayout.strideUnits64B == 120);
    assert(linearLayout.surfaceSizeBytes == 8294400); // 7680 * 1080 = 2025 * 4096

    // Tiling metadata check (XTiled: 512B width align, 8 row align; YTiled: 128B, 32 row align)
    SurfaceLayout xLayout {}, yLayout {};
    assert(IntelXeSurfaceManager::computeSurfaceLayout(
        {1000, 100, PixelFormatKind::XRGB8888, TilingMode::XTiled, true, true}, xLayout));
    assert(xLayout.strideBytes == 4096); // 4000 aligned up to 512 -> 4096
    assert(xLayout.alignedHeight == 104); // 100 aligned up to 8 -> 104

    assert(IntelXeSurfaceManager::computeSurfaceLayout(
        {1000, 100, PixelFormatKind::XRGB8888, TilingMode::YTiled, true, true}, yLayout));
    assert(yLayout.strideBytes == 4096); // 4000 aligned up to 128 -> 4096
    assert(yLayout.alignedHeight == 128); // 100 aligned up to 32 -> 128

    // Allocation failure propagation
    mm.setSimulateAllocFailure(true);
    assert(!sm.createSurface({1920, 1080, PixelFormatKind::XRGB8888, TilingMode::Linear, true, true}, surfId));
    mm.setSimulateAllocFailure(false);

    // Create 1920x1080 XRGB8888 surface: NOT scanoutEligible until GGTT-mapped!
    assert(sm.createSurface({1920, 1080, PixelFormatKind::XRGB8888, TilingMode::Linear, true, true}, surfId));
    const SurfaceDesc *s = sm.getSurface(surfId);
    assert(s && s->active && !s->ggttMapped && !s->scanoutEligible);
    ScanoutValidationResult val = sm.validateForScanout(surfId);
    assert(!val.eligible);

    // Bind to GGTT -> becomes scanoutEligible with prepared PLANE_SURF_A / PLANE_STRIDE_A
    assert(sm.bindToGgtt(surfId, GgttCachePolicy::Uncached));
    s = sm.getSurface(surfId);
    assert(s && s->ggttMapped && s->scanoutEligible);
    val = sm.validateForScanout(surfId);
    assert(val.eligible);
    assert(val.planeSurfReg == static_cast<uint32_t>(s->ggttOffset));
    assert(val.planeStrideReg == 120U);

    // Hardware backend integration: prepares metadata but keeps hardware scanout disabled
    IntelXeHardwareDisplayBackend hwBackend {};
    hwBackend.attachMemorySubsystems(&ggtt, &mm, &sm);
    assert(hwBackend.hasMemorySubsystems());
    assert(!hwBackend.supportsHardwareScanout());
    ScanoutValidationResult hwVal {};
    assert(hwBackend.prepareScanoutSurface(surfId, hwVal));
    assert(hwVal.eligible && hwVal.planeStrideReg == 120U);

    // Unbind -> scanoutEligible returns to false
    assert(sm.unbindFromGgtt(surfId));
    assert(!sm.getSurface(surfId)->scanoutEligible);
    assert(!hwBackend.prepareScanoutSurface(surfId, hwVal));

    // Destroy & double-destroy protection
    assert(sm.destroySurface(surfId));
    assert(!sm.destroySurface(surfId));
    assert(mm.allocatedBytes() == 0);

    // SoftwareDisplayBackend remains operational without physical GPU
    SoftwareDisplayBackend soft {};
    DisplayEngineSnapshot deSnap {};
    deSnap.integrity = SnapshotIntegrity::Valid;
    DisplayHardwareSnapshot hwSnap {};
    assert(soft.initialize(deSnap, hwSnap));
    DisplayModeDesc mode {};
    mode.modeId = 1;
    mode.width  = 1920;
    mode.height = 1080;
    assert(soft.configureMode(mode));
    assert(soft.simulatedLayout().valid && soft.simulatedLayout().bytesPerRow == 7680);
    soft.shutdown();

    printf("[PASS] 4. SurfaceManager, tiling, scanout gating & backend integration\n");
}

int main() {
    testGgttPteAndValidation();
    testGgttAllocatorAndMappings();
    testMemoryManager();
    testSurfaceManagerAndIntegration();
    printf("All GPU Memory Manager, GGTT & SurfaceManager tests passed.\n");
    return 0;
}
