#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "IntelXeFramebuffer/IntelXePPGTT.hpp"
#include "IntelXeFramebuffer/IntelXeMemoryManager.hpp"
#include "IntelXeFramebuffer/IntelXeGGTT.hpp"

using namespace IntelXe;

int main() {
    IntelXeMemoryManager memMgr;
    assert(memMgr.initialize(kDefaultGraphicsBudgetBytes, nullptr));

    IntelXePPGTT ppgtt;
    assert(ppgtt.initialize(&memMgr));
    assert(ppgtt.pml4PhysAddr() != 0ULL);
    assert(ppgtt.activeMappedPageCount() == 0U);

    // 1. Allocate and map > 256 buffers of varying sizes (4 KB .. 1 MB) sharing 2 MB PT tables.
    struct AllocRec {
        uint64_t va;
        uint32_t pages;
        uint64_t phys0;
    };
    std::vector<AllocRec> allocs;
    allocs.reserve(300);

    uint64_t physCursor = 0x100000000ULL;
    for (uint32_t i = 0; i < 300U; ++i) {
        const uint32_t pages = (i % 16U) + 1U; // 4 KB .. 64 KB
        uint64_t va = 0ULL;
        assert(ppgtt.allocateVaRange(pages, 1U, va));
        assert((va & 0xFFFULL) == 0ULL);
        assert(va >= IntelXePPGTT::kUserVaPoolBase && va < IntelXePPGTT::kUserVaPoolEnd);

        std::vector<uint64_t> phys(pages);
        for (uint32_t p = 0; p < pages; ++p) {
            phys[p] = physCursor;
            physCursor += kGgttPageSize;
        }
        const PpgttCachePolicy pol = (i % 3U == 0U)
            ? PpgttCachePolicy::WriteBack
            : ((i % 3U == 1U) ? PpgttCachePolicy::WriteCombine : PpgttCachePolicy::Uncached);
        assert(ppgtt.mapPhysicalPages4K(va, phys.data(), pages, pol));

        // Guard page immediately after allocation must remain unmapped!
        uint64_t guardPte = 0;
        assert(!ppgtt.readMappedPte(va + static_cast<uint64_t>(pages) * kGgttPageSize, guardPte));

        uint64_t firstPte = 0;
        assert(ppgtt.readMappedPte(va, firstPte));
        assert((firstPte & kGgttPteAddrMask) == phys[0]);

        allocs.push_back({va, pages, phys[0]});
    }

    // 2. Partial unmap of even entries without disturbing odd neighbors in the same 2 MB PT page!
    for (size_t i = 0; i < allocs.size(); i += 2) {
        assert(ppgtt.unmapRange4K(allocs[i].va, allocs[i].pages));
        assert(ppgtt.freeVaRange(allocs[i].va, allocs[i].pages));
        uint64_t pte = 0;
        assert(!ppgtt.readMappedPte(allocs[i].va, pte));
    }
    for (size_t i = 1; i < allocs.size(); i += 2) {
        uint64_t pte = 0;
        assert(ppgtt.readMappedPte(allocs[i].va, pte));
        assert((pte & kGgttPteAddrMask) == allocs[i].phys0);
    }

    // 3. Large 64 MB buffer spanning multiple 2 MB PD regions & crossing > 1 GB boundary.
    const uint32_t bigPages = (64U * 1024U * 1024U) / 4096U; // 16384 pages = 64 MB
    uint64_t bigVa = 0ULL;
    assert(ppgtt.allocateVaRange(bigPages, 16U, bigVa));
    assert((bigVa & 0xFFFFULL) == 0ULL);
    std::vector<uint64_t> bigPhys(bigPages);
    for (uint32_t p = 0; p < bigPages; ++p) {
        bigPhys[p] = physCursor;
        physCursor += kGgttPageSize;
    }
    assert(ppgtt.mapPhysicalPages4K(bigVa, bigPhys.data(), bigPages, PpgttCachePolicy::WriteBack));

    // Also test explicit high VA > 3 GB (PDPT[3])
    const uint64_t highVa = 0xD0001000ULL;
    uint64_t highPhys[2] = { 0x180000000ULL, 0x180002000ULL };
    assert(ppgtt.mapPhysicalPages4K(highVa, highPhys, 2U, PpgttCachePolicy::Uncached));
    uint64_t pteHigh = 0;
    assert(ppgtt.readMappedPte(highVa + kGgttPageSize, pteHigh));
    assert((pteHigh & kGgttPteAddrMask) == highPhys[1]);
    assert(ppgtt.unmapRange4K(highVa, 2U));

    // 4. Clean up remaining mappings
    assert(ppgtt.unmapRange4K(bigVa, bigPages));
    assert(ppgtt.freeVaRange(bigVa, bigPages));
    for (size_t i = 1; i < allocs.size(); i += 2) {
        assert(ppgtt.unmapRange4K(allocs[i].va, allocs[i].pages));
        assert(ppgtt.freeVaRange(allocs[i].va, allocs[i].pages));
    }
    assert(ppgtt.activeMappedPageCount() == 0U);

    ppgtt.shutdown();
    memMgr.shutdown();
    std::puts("[PASS] 4-level 4GB PPGTT 4KB granularity, guard pages, >256 allocs & partial unmap");
    return 0;
}
