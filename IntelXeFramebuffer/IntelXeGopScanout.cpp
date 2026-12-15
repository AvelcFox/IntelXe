#include "IntelXeGopScanout.hpp"
#include "IntelXeRegisters.hpp"

#include <string.h>
#ifdef KERNEL
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#endif

namespace IntelXe {

bool IntelXeGopScanout::verifyGopPipelineCompatible(const IMmioAccessor &mmio,
                                                    GopSavedState &outSaved,
                                                    const char *&outReason) {
    outSaved  = {};
    outReason = "ok";

    if (!mmio.read32(Regs::kPlaneCtlA, outSaved.planeCtlA) ||
        !mmio.read32(Regs::kPlaneStrideA, outSaved.planeStrideA) ||
        !mmio.read32(Regs::kPlaneSizeA, outSaved.planeSizeA) ||
        !mmio.read32(Regs::kPlaneSurfA, outSaved.planeSurfA) ||
        !mmio.read32(Regs::kTransConfA, outSaved.transConfA) ||
        !mmio.read32(Regs::kDdiBufCtlA, outSaved.ddiBufCtlA)) {
        outReason = "mmio_read_failed";
        return false;
    }

    if ((outSaved.planeCtlA & Regs::kPlaneCtlEnable) == 0U) {
        outReason = "plane_a_disabled";
        return false;
    }
    if ((outSaved.planeCtlA & Regs::kPlaneCtlFormatMask) != Regs::kPlaneCtlFormatXrgb8888) {
        outReason = "plane_a_format_not_xrgb8888";
        return false;
    }
    if ((outSaved.planeCtlA & Regs::kPlaneCtlTiledMask) != 0U) {
        outReason = "plane_a_not_linear";
        return false;
    }
    if ((outSaved.planeStrideA & Regs::kPlaneStrideMask) != 120U) {
        outReason = "plane_a_stride_not_7680";
        return false;
    }

    const uint32_t width  = (outSaved.planeSizeA & 0xFFFFU) + 1U;
    const uint32_t height = ((outSaved.planeSizeA >> 16) & 0xFFFFU) + 1U;
    if (width != 1920U || height != 1080U) {
        outReason = "plane_a_size_not_1920x1080";
        return false;
    }

    const uint32_t transReq = Regs::kTransConfEnable | Regs::kTransConfState;
    if ((outSaved.transConfA & transReq) != transReq) {
        outReason = "transcoder_a_not_active";
        return false;
    }
    if ((outSaved.ddiBufCtlA & Regs::kDdiBufCtlEnable) == 0U) {
        outReason = "ddi_a_not_enabled";
        return false;
    }

    outSaved.valid = true;
    return true;
}

bool IntelXeGopScanout::findFreeGgttRange(const IGgttBackend &ggttBackend, uint32_t pageCount,
                                          uint32_t searchStartEntry, uint32_t searchEndEntry,
                                          uint32_t gopSurfEntry, uint32_t &outStartEntry) {
    outStartEntry = 0;
    if (pageCount == 0 || searchStartEntry < 0x1000U ||
        searchEndEntry <= searchStartEntry ||
        pageCount > (searchEndEntry - searchStartEntry)) {
        return false;
    }

    const uint64_t gopEnd = static_cast<uint64_t>(gopSurfEntry) + pageCount;
    uint32_t runStart = searchStartEntry;
    uint32_t runLen = 0;

    // Pass 0: strictly zero PTEs
    for (uint32_t entry = searchStartEntry; entry < searchEndEntry; ++entry) {
        if (static_cast<uint64_t>(entry) >= gopSurfEntry &&
            static_cast<uint64_t>(entry) < gopEnd) {
            runLen = 0;
            runStart = entry + 1U;
            continue;
        }
        uint64_t pte = 0;
        if (!ggttBackend.readPte(entry, pte) || pte != 0ULL) {
            runLen = 0;
            runStart = entry + 1U;
            continue;
        }
        if (runLen == 0) {
            runStart = entry;
        }
        ++runLen;
        if (runLen == pageCount) {
            outStartEntry = runStart;
            return true;
        }
    }

    // Pass 1: unmapped entries (bit 0 Valid == 0)
    runLen = 0;
    runStart = searchStartEntry;
    for (uint32_t entry = searchStartEntry; entry < searchEndEntry; ++entry) {
        if (static_cast<uint64_t>(entry) >= gopSurfEntry &&
            static_cast<uint64_t>(entry) < gopEnd) {
            runLen = 0;
            runStart = entry + 1U;
            continue;
        }
        uint64_t pte = 0;
        if (!ggttBackend.readPte(entry, pte) || (pte & 1ULL) != 0ULL) {
            runLen = 0;
            runStart = entry + 1U;
            continue;
        }
        if (runLen == 0) {
            runStart = entry;
        }
        ++runLen;
        if (runLen == pageCount) {
            outStartEntry = runStart;
            return true;
        }
    }

    // Pass 2 & 3: upper aperture (>= 128 MB, < 256 MB) uninitialized UEFI GSM DRAM
    const uint32_t upperStart = (searchStartEntry > 0x8000U) ? searchStartEntry : 0x8000U;
    const uint32_t upperEnd   = (searchEndEntry < 0x10000U) ? searchEndEntry : 0x10000U;
    if (upperEnd > upperStart && (upperEnd - upperStart) >= pageCount) {
        runLen = 0;
        runStart = upperStart;
        for (uint32_t entry = upperStart; entry < upperEnd; ++entry) {
            if (static_cast<uint64_t>(entry) >= gopSurfEntry &&
                static_cast<uint64_t>(entry) < gopEnd) {
                runLen = 0;
                runStart = entry + 1U;
                continue;
            }
            uint64_t pte = 0;
            if (!ggttBackend.readPte(entry, pte)) {
                runLen = 0;
                runStart = entry + 1U;
                continue;
            }
            const DecodedGgttPte dec = IntelXeGGTT::decodePte(pte);
            if (!dec.valid || dec.hasReservedSet) {
                if (runLen == 0) {
                    runStart = entry;
                }
                ++runLen;
                if (runLen == pageCount) {
                    outStartEntry = runStart;
                    return true;
                }
            } else {
                runLen = 0;
                runStart = entry + 1U;
            }
        }

        for (uint32_t winStart = upperStart; (winStart + pageCount) <= upperEnd; winStart += 64U) {
            if (static_cast<uint64_t>(winStart) < gopEnd &&
                static_cast<uint64_t>(winStart) + pageCount > gopSurfEntry) {
                continue;
            }
            uint32_t garbageCount = 0;
            uint32_t validRun     = 0;
            uint32_t maxValidRun  = 0;
            bool     readFailed   = false;
            for (uint32_t i = 0; i < pageCount; ++i) {
                uint64_t pte = 0;
                if (!ggttBackend.readPte(winStart + i, pte)) {
                    readFailed = true;
                    break;
                }
                const DecodedGgttPte dec = IntelXeGGTT::decodePte(pte);
                if (!dec.valid || dec.hasReservedSet) {
                    if (dec.hasReservedSet) {
                        ++garbageCount;
                    }
                    validRun = 0;
                } else {
                    ++validRun;
                    if (validRun > maxValidRun) {
                        maxValidRun = validRun;
                    }
                    if (maxValidRun > 4U) {
                        break;
                    }
                }
            }
            if (!readFailed && maxValidRun <= 4U && (garbageCount * 10U) >= (pageCount * 9U)) {
                outStartEntry = winStart;
                return true;
            }
        }

        // Pass 4: Uniform UEFI firmware scratch-page fill in upper aperture [128 MB .. 256 MB).
        // Tiger Lake UEFI GOP commonly pre-populates all unused GGTT entries with a single
        // identical scratch-page PTE (e.g. 0x0000000274060001 repeated >40,000 times).
        // A real linear framebuffer or active buffer maps distinct ascending physical pages,
        // never thousands of identical PTEs pointing to the exact same 4 KB physical page.
        uint64_t prevPte = 0ULL;
        uint32_t sameRun = 0U;
        uint32_t sameStart = upperStart;
        uint64_t gopFirstPte = 0ULL;
        (void)ggttBackend.readPte(gopSurfEntry, gopFirstPte);
        const uint32_t requiredScratchRun = (pageCount + 64U > 8192U) ? (pageCount + 64U) : 8192U;
        for (uint32_t entry = upperStart; entry < upperEnd; ++entry) {
            if (static_cast<uint64_t>(entry) >= gopSurfEntry &&
                static_cast<uint64_t>(entry) < gopEnd) {
                sameRun = 0U;
                prevPte = 0ULL;
                continue;
            }
            uint64_t pte = 0ULL;
            if (!ggttBackend.readPte(entry, pte) || pte == 0ULL || pte == gopFirstPte) {
                sameRun = 0U;
                prevPte = 0ULL;
                continue;
            }
            if (sameRun > 0U && pte == prevPte) {
                ++sameRun;
                if (sameRun >= requiredScratchRun) {
                    outStartEntry = sameStart;
                    return true;
                }
            } else {
                prevPte = pte;
                sameStart = entry;
                sameRun = 1U;
            }
        }
    }

    return false;
}

bool IntelXeGopScanout::rollbackPtes(IGgttBackend &ggttBackend, uint32_t startEntry, uint32_t count) {
    bool writesOk = true;
    for (uint32_t i = 0; i < count; ++i) {
        if (!ggttBackend.writePte(startEntry + i, 0ULL)) {
            writesOk = false;
        }
    }
    if (count == 0) {
        return true;
    }
    const bool flushOk = ggttBackend.flushTlb();
    return writesOk && flushOk;
}

bool IntelXeGopScanout::mapAndVerifyPtes(IGgttBackend &ggttBackend, uint32_t startEntry,
                                         const IntelXeMemoryManager &memMgr, uint32_t memObjId,
                                         uint32_t pageCount) {
    if (!ggttBackend.isWritable() || pageCount == 0) {
        return false;
    }

    // Write PTEs (Uncached PAT=0, Valid=1)
    for (uint32_t i = 0; i < pageCount; ++i) {
        const uint64_t pagePhys = memMgr.getPagePhysAddr(memObjId, i);
        uint64_t expectedPte = 0;
        if (pagePhys == 0 || !IntelXeGGTT::isValidPhysAddr(pagePhys) ||
            !IntelXeGGTT::encodePte(pagePhys, GgttCachePolicy::Uncached, true, expectedPte) ||
            !ggttBackend.writePte(startEntry + i, expectedPte)) {
            return false;
        }
    }

    if (!ggttBackend.flushTlb()) {
        return false;
    }

    // Read back and verify EVERY PTE (PA, PAT, Valid bit, Reserved bits)
    for (uint32_t i = 0; i < pageCount; ++i) {
        const uint64_t pagePhys = memMgr.getPagePhysAddr(memObjId, i);
        uint64_t expectedPte = 0;
        IntelXeGGTT::encodePte(pagePhys, GgttCachePolicy::Uncached, true, expectedPte);

        uint64_t actualPte = 0;
        if (!ggttBackend.readPte(startEntry + i, actualPte) || actualPte != expectedPte) {
            return false;
        }

        const DecodedGgttPte dec = IntelXeGGTT::decodePte(actualPte);
        if (!dec.valid || dec.physAddr != pagePhys || dec.patIndex != 0 || dec.hasReservedSet) {
            return false;
        }
    }

    return true;
}

bool IntelXeGopScanout::activateDiagnosticScanout(IMmioAccessor &mmio,
                                                IGgttBackend &ggttBackend,
                                                IntelXeMemoryManager &memMgr,
                                                IntelXeSurfaceManager &surfMgr,
                                                uint32_t searchStartEntry,
                                                uint32_t searchEndEntry,
                                                bool drawDiagPattern) {
    fSaved        = {};
    fResult       = {};
    fSurfaceId    = 0;
    fPtesWritten  = false;
    fSurfSwitched = false;

    if (!mmio.isWritable() || !ggttBackend.isWritable()) {
        fResult.failureReason = "hardware_writes_disabled";
        return false;
    }
    if (!memMgr.isInitialized() || !surfMgr.isInitialized()) {
        fResult.failureReason = "memory_or_surface_mgr_uninitialized";
        return false;
    }

    // 1. Verify active UEFI GOP pipeline compatibility without modifying any registers
    const char *compatReason = nullptr;
    if (!verifyGopPipelineCompatible(mmio, fSaved, compatReason)) {
        fResult.failureReason = compatReason;
        return false;
    }
    fResult.compatible = true;

    // 2. Allocate 1920x1080 XRGB8888 Linear diagnostic surface (separate from GOP)
    SurfaceCreateParams sp {};
    sp.width       = 1920U;
    sp.height      = 1080U;
    sp.format      = PixelFormatKind::XRGB8888;
    sp.tiling      = TilingMode::Linear;
    sp.cpuVisible  = true;
    sp.scanoutGoal = true;

    if (!surfMgr.createSurface(sp, fSurfaceId)) {
        fResult.failureReason = "surface_alloc_failed";
        return false;
    }
    const SurfaceDesc *surf = surfMgr.getSurface(fSurfaceId);
    if (!surf || !surf->layout.valid || surf->layout.strideBytes != 7680U ||
        surf->cpuPhysAddr == 0) {
        surfMgr.destroySurface(fSurfaceId);
        fSurfaceId            = 0;
        fResult.failureReason = "invalid_surface_backing";
        return false;
    }

    // Fill diagnostic RGB/border/geometry pattern when requested, or seamlessly
    // preserve the existing UEFI GOP frame (fallback: clean black) before switching PLANE_SURF_A.
    const uint32_t pageCount = static_cast<uint32_t>(surf->layout.surfaceSizeBytes >> kGgttPageShift);
    const uint32_t gopEntry  = (fSaved.planeSurfA & Regs::kPlaneSurfAddrMask) >> kGgttPageShift;
    if (drawDiagPattern) {
        surfMgr.fillDiagnosticPattern(fSurfaceId);
    } else if (surf->cpuVirtAddr && surf->layout.surfaceSizeBytes > 0) {
        bool copiedGop = false;
#ifdef KERNEL
        uint64_t firstPte = 0;
        if (ggttBackend.readPte(gopEntry, firstPte)) {
            const DecodedGgttPte firstDec = IntelXeGGTT::decodePte(firstPte);
            if (firstDec.valid && firstDec.physAddr != 0) {
                bool contiguous = true;
                for (uint32_t i = 1; i < pageCount; ++i) {
                    uint64_t pte = 0;
                    if (!ggttBackend.readPte(gopEntry + i, pte)) {
                        contiguous = false;
                        break;
                    }
                    const DecodedGgttPte dec = IntelXeGGTT::decodePte(pte);
                    if (!dec.valid || dec.physAddr != firstDec.physAddr + (static_cast<uint64_t>(i) << kGgttPageShift)) {
                        contiguous = false;
                        break;
                    }
                }
                if (contiguous) {
                    IODeviceMemory *gopMem = IODeviceMemory::withRange(
                        static_cast<IOPhysicalAddress>(firstDec.physAddr),
                        static_cast<IOPhysicalLength>(surf->layout.surfaceSizeBytes));
                    if (gopMem) {
                        IOMemoryMap *gopMap = gopMem->map(kIOMapInhibitCache | kIOMapReadOnly);
                        if (gopMap && gopMap->getVirtualAddress() != 0) {
                            memcpy(surf->cpuVirtAddr,
                                   reinterpret_cast<const void *>(gopMap->getVirtualAddress()),
                                   static_cast<size_t>(surf->layout.surfaceSizeBytes));
                            copiedGop = true;
                        }
                        if (gopMap) {
                            gopMap->release();
                        }
                        gopMem->release();
                    }
                } else {
                    uint8_t *dstBytes = static_cast<uint8_t *>(surf->cpuVirtAddr);
                    copiedGop = true;
                    for (uint32_t i = 0; i < pageCount; ++i) {
                        uint64_t pte = 0;
                        const DecodedGgttPte dec = ggttBackend.readPte(gopEntry + i, pte)
                            ? IntelXeGGTT::decodePte(pte) : DecodedGgttPte{};
                        bool pageOk = false;
                        if (dec.valid && dec.physAddr != 0) {
                            IODeviceMemory *pageMem = IODeviceMemory::withRange(
                                static_cast<IOPhysicalAddress>(dec.physAddr), kGgttPageSize);
                            if (pageMem) {
                                IOMemoryMap *pageMap = pageMem->map(kIOMapInhibitCache | kIOMapReadOnly);
                                if (pageMap && pageMap->getVirtualAddress() != 0) {
                                    memcpy(dstBytes + (static_cast<size_t>(i) << kGgttPageShift),
                                           reinterpret_cast<const void *>(pageMap->getVirtualAddress()),
                                           kGgttPageSize);
                                    pageOk = true;
                                }
                                if (pageMap) {
                                    pageMap->release();
                                }
                                pageMem->release();
                            }
                        }
                        if (!pageOk) {
                            bzero(dstBytes + (static_cast<size_t>(i) << kGgttPageShift), kGgttPageSize);
                        }
                    }
                }
            }
        }
#endif
        if (!copiedGop) {
            memset(surf->cpuVirtAddr, 0, static_cast<size_t>(surf->layout.surfaceSizeBytes));
        }
    }
    memMgr.flushCpuCache(surf->memoryObjectId);

    // 3. Scan GGTT for a verified free contiguous range (never assume free!)
    uint32_t startEntry      = 0;

    ggttBackend.readPte(0x2000U, fResult.ggttSample2000);
    ggttBackend.readPte(0x4000U, fResult.ggttSample4000);
    ggttBackend.readPte(0x8000U, fResult.ggttSample8000);
    ggttBackend.readPte(0xC000U, fResult.ggttSampleC000);
    ggttBackend.readPte(0xF000U, fResult.ggttSampleF000);
    ggttBackend.readPte(0x10000U, fResult.ggttSample10000);

    if (!findFreeGgttRange(ggttBackend, pageCount, searchStartEntry, searchEndEntry,
                           gopEntry, startEntry)) {
        uint32_t curRun = 0;
        uint32_t sameRun = 0;
        uint64_t prevPte = 0;
        bool hasPrev = false;
        const uint32_t diagEnd = (searchEndEntry > 0x10000U) ? 0x10000U : searchEndEntry;
        for (uint32_t e = searchStartEntry; e < diagEnd; ++e) {
            uint64_t pte = 0;
            if (!ggttBackend.readPte(e, pte)) {
                ++fResult.ggttReadErrors;
                curRun = 0;
                sameRun = 0;
                hasPrev = false;
            } else {
                if ((pte & 1ULL) == 0ULL &&
                    !(e >= gopEntry && e < (gopEntry + pageCount))) {
                    ++curRun;
                    if (curRun > fResult.ggttInvalidRunMax) {
                        fResult.ggttInvalidRunMax = curRun;
                    }
                } else {
                    curRun = 0;
                }
                if (hasPrev && pte == prevPte) {
                    ++sameRun;
                } else {
                    prevPte = pte;
                    hasPrev = true;
                    sameRun = 1;
                }
                if (sameRun > fResult.ggttSameRunMax) {
                    fResult.ggttSameRunMax = sameRun;
                    fResult.ggttSameRunPte = pte;
                }
            }
        }
        surfMgr.destroySurface(fSurfaceId);
        fSurfaceId            = 0;
        fResult.failureReason = "no_contiguous_free_ggtt_range";
        return false;
    }

    const uint64_t newGgttOffset = static_cast<uint64_t>(startEntry) << kGgttPageShift;
    if (newGgttOffset > 0xFFFFFFFFULL ||
        surf->layout.surfaceSizeBytes > (0x100000000ULL - newGgttOffset)) {
        surfMgr.destroySurface(fSurfaceId);
        fSurfaceId            = 0;
        fResult.failureReason = "ggtt_offset_out_of_32bit_plane_bounds";
        return false;
    }

    fResult.ggttRangeFound = true;
    fResult.ggttStartEntry = startEntry;
    fResult.ggttPageCount  = pageCount;
    fResult.newGgttOffset  = newGgttOffset;

    // 4. Write GGTT PTEs and verify every single PTE via readback
    // From this point onward, treat the whole range as potentially populated.
    // A partial PTE write must be rolled back before the backing surface is freed.
    fPtesWritten = true;
    if (!mapAndVerifyPtes(ggttBackend, startEntry, memMgr, surf->memoryObjectId, pageCount)) {
        fResult.failureReason = "ggtt_pte_map_or_verify_failed";
        restoreAndCleanup(mmio, ggttBackend, surfMgr);
        return false;
    }
    fResult.pteVerified = true;

    // 5. Minimal scanout switch: write ONLY PLANE_SURF_A (preserving all other GOP regs)
    const uint32_t newSurfReg = static_cast<uint32_t>(newGgttOffset) & Regs::kPlaneSurfAddrMask;
    if (!mmio.write32(Regs::kPlaneSurfA, newSurfReg)) {
        fResult.failureReason = "plane_surf_write_failed";
        restoreAndCleanup(mmio, ggttBackend, surfMgr);
        return false;
    }
    fSurfSwitched           = true;
    fResult.surfaceSwitched = true;

    // 6. Post-switch verification: Plane, PLANE_SURF_A, Transcoder, DDI
    uint32_t rbSurf = 0, rbPlane = 0, rbTrans = 0, rbDdi = 0;
    const bool readOk =
        mmio.read32(Regs::kPlaneSurfA, rbSurf) &&
        mmio.read32(Regs::kPlaneCtlA, rbPlane) &&
        mmio.read32(Regs::kTransConfA, rbTrans) &&
        mmio.read32(Regs::kDdiBufCtlA, rbDdi);

    const bool stateOk =
        readOk &&
        (rbSurf == newSurfReg) &&
        ((rbPlane & Regs::kPlaneCtlEnable) != 0U) &&
        ((rbTrans & (Regs::kTransConfEnable | Regs::kTransConfState)) ==
         (Regs::kTransConfEnable | Regs::kTransConfState)) &&
        ((rbDdi & Regs::kDdiBufCtlEnable) != 0U);

    if (!stateOk) {
        fResult.failureReason = "post_switch_verification_failed";
        restoreAndCleanup(mmio, ggttBackend, surfMgr);
        return false;
    }

    fResult.postCheckOk = true;
    return true;
}

bool IntelXeGopScanout::restoreAndCleanup(IMmioAccessor &mmio, IGgttBackend &ggttBackend,
                                          IntelXeSurfaceManager &surfMgr) {
    if (fSurfSwitched) {
        if (!mmio.write32(Regs::kPlaneSurfA, fSaved.planeSurfA)) {
            // Do NOT free GGTT or memory if we could not write original PLANE_SURF_A back!
            fResult.restored       = false;
            fResult.resourcesFreed = false;
            return false;
        }

        bool confirmed = false;
        for (uint32_t i = 0; i < kMaxRestorePollTries; ++i) {
            uint32_t rbSurf = 0;
            uint32_t rbLive = 0;
            const bool surfOk = mmio.read32(Regs::kPlaneSurfA, rbSurf) && (rbSurf == fSaved.planeSurfA);
            const bool liveOk = mmio.read32(Regs::kPlaneSurfLiveA, rbLive)
                                    ? ((rbLive & Regs::kPlaneSurfAddrMask) ==
                                       (fSaved.planeSurfA & Regs::kPlaneSurfAddrMask))
                                    : true;
            if (surfOk && liveOk) {
                confirmed = true;
                break;
            }
#ifdef KERNEL
            IOSleep(1);
#endif
        }
        if (!confirmed) {
            // Do NOT free GGTT or memory if restoration is unconfirmed!
            fResult.restored       = false;
            fResult.resourcesFreed = false;
            return false;
        }
        fSurfSwitched    = false;
        fResult.restored = true;
    }

    if (fPtesWritten) {
        if (!rollbackPtes(ggttBackend, fResult.ggttStartEntry, fResult.ggttPageCount)) {
            // Keep the backing surface alive while any GGTT entry may still reference it.
            fResult.resourcesFreed = false;
            return false;
        }
        fPtesWritten = false;
    }

    if (fSurfaceId != 0) {
        if (!surfMgr.destroySurface(fSurfaceId)) {
            fResult.resourcesFreed = false;
            return false;
        }
        fSurfaceId = 0;
    }
    fResult.resourcesFreed = true;
    return true;
}

} // namespace IntelXe
