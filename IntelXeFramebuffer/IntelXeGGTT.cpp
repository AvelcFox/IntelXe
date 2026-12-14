#include "IntelXeGGTT.hpp"
#include "IntelXeMMIO.hpp"
#include "IntelXeRegisters.hpp"

namespace IntelXe {

// --- IntelXeHardwareGgttBackend (Read-Only by default; opt-in for Stage E) ---

bool IntelXeHardwareGgttBackend::isWritable() const {
#ifdef KERNEL
    return fHardwareEnabled && fMmio != nullptr && fMmio->isWritable();
#else
    return false;
#endif
}

bool IntelXeHardwareGgttBackend::writePte(uint32_t entryIndex, uint64_t pteValue) {
#ifdef KERNEL
    if (!isWritable()) {
        return false;
    }
    return fMmio->writeGgttPte64(entryIndex, pteValue);
#else
    (void)entryIndex;
    (void)pteValue;
    return false;
#endif
}

bool IntelXeHardwareGgttBackend::readPte(uint32_t entryIndex, uint64_t &outPte) const {
#ifdef KERNEL
    if (!fMmio || !fMmio->isMapped()) {
        outPte = 0;
        return false;
    }
    return fMmio->readGgttPte64(entryIndex, outPte);
#else
    (void)entryIndex;
    outPte = 0;
    return false;
#endif
}

bool IntelXeHardwareGgttBackend::flushTlb() {
#ifdef KERNEL
    if (!isWritable()) {
        return false;
    }
    // Posting read on entry 0 ensures PCIe posted writes to GGTT PTEs reach hardware.
    uint64_t dummy = 0;
    if (!fMmio->readGgttPte64(0, dummy)) {
        return false;
    }
    // Invalidate GGTT TLB via GFX_FLSH_CNTL_GEN6 (0x101008) as done in Linux i915 gen8_ggtt_invalidate.
    if (!fMmio->write32(Regs::kGfxFlshCntlGen6, Regs::kGfxFlshCntlEn)) {
        return false;
    }
    uint32_t postRead = 0;
    (void)fMmio->read32(Regs::kGfxFlshCntlGen6, postRead);
    return true;
#else
    return false;
#endif
}

// --- MockGgttBackend ---

bool MockGgttBackend::writePte(uint32_t entryIndex, uint64_t pteValue) {
    if (!fWritable || entryIndex < fBaseEntry) {
        return false;
    }
    const uint32_t localIdx = entryIndex - fBaseEntry;
    if (localIdx >= kMaxMockEntries) {
        return false;
    }
    fPtes[localIdx] = pteValue;
    ++fWriteCount;
    return true;
}

bool MockGgttBackend::readPte(uint32_t entryIndex, uint64_t &outPte) const {
    if (entryIndex < fBaseEntry) {
        outPte = 0;
        return false;
    }
    const uint32_t localIdx = entryIndex - fBaseEntry;
    if (localIdx >= kMaxMockEntries) {
        outPte = 0;
        return false;
    }
    outPte = fPtes[localIdx];
    return true;
}

bool MockGgttBackend::flushTlb() {
    if (!fWritable) {
        return false;
    }
    ++fFlushCount;
    return true;
}

void MockGgttBackend::reset() {
    for (size_t i = 0; i < kMaxMockEntries; ++i) {
        fPtes[i] = 0;
    }
    fBaseEntry  = 0;
    fWriteCount = 0;
    fFlushCount = 0;
    fWritable   = true;
}

// --- IntelXeGGTT Pure PTE Helpers ---

bool IntelXeGGTT::isValidPhysAddr(uint64_t physAddr, uint8_t physAddrBits) {
    if (physAddrBits < kGgttPageShift || physAddrBits > 52U) {
        return false;
    }
    if ((physAddr & (kGgttPageSize - 1ULL)) != 0) {
        return false;
    }
    const uint64_t maxAddr = (physAddrBits == 64U) ? ~0ULL : ((1ULL << physAddrBits) - 1ULL);
    return physAddr <= maxAddr;
}

uint8_t IntelXeGGTT::patIndexForPolicy(GgttCachePolicy policy) {
    return static_cast<uint8_t>(policy) & 0x07U;
}

bool IntelXeGGTT::encodePte(uint64_t physAddr, GgttCachePolicy cache, bool valid,
                            uint64_t &outPte, uint8_t physAddrBits) {
    outPte = 0;
    if (!valid) {
        // Invalid/unmapped PTE: 0 (not present, no physical address)
        return true;
    }
    if (physAddr == 0 || !isValidPhysAddr(physAddr, physAddrBits)) {
        return false;
    }

    const uint64_t addrMask = ((1ULL << physAddrBits) - 1ULL) & ~(kGgttPageSize - 1ULL);
    const uint8_t patIdx    = patIndexForPolicy(cache);

    uint64_t pte = (physAddr & addrMask) | kGgttPteValidBit;
    if (patIdx & 0x01U) { pte |= kGgttPtePatBit0; }
    if (patIdx & 0x02U) { pte |= kGgttPtePatBit1; }
    if (patIdx & 0x04U) { pte |= kGgttPtePatBit2; }

    outPte = pte;
    return true;
}

DecodedGgttPte IntelXeGGTT::decodePte(uint64_t rawPte, uint8_t physAddrBits) {
    DecodedGgttPte dec {};
    dec.rawPte = rawPte;
    dec.valid  = (rawPte & kGgttPteValidBit) != 0;

    uint8_t pat = 0;
    if (rawPte & kGgttPtePatBit0) { pat |= 0x01U; }
    if (rawPte & kGgttPtePatBit1) { pat |= 0x02U; }
    if (rawPte & kGgttPtePatBit2) { pat |= 0x04U; }
    dec.patIndex = pat;

    if (physAddrBits >= kGgttPageShift && physAddrBits <= 52U) {
        const uint64_t addrMask = ((1ULL << physAddrBits) - 1ULL) & ~(kGgttPageSize - 1ULL);
        dec.physAddr = rawPte & addrMask;
        const uint64_t allowedMask = addrMask | kGgttPteKnownFlagsMask;
        dec.hasReservedSet = (rawPte & ~allowedMask) != 0;
    } else {
        dec.hasReservedSet = true;
    }

    return dec;
}

// --- IntelXeGGTT Address Space & Range Management ---

bool IntelXeGGTT::isPowerOfTwo(uint64_t val) {
    return val != 0 && (val & (val - 1ULL)) == 0;
}

bool IntelXeGGTT::initialize(uint64_t apertureBytes, uint64_t reservedLowBytes,
                             uint64_t gmadrBytes, IGgttBackend *backend) {
    reset();
    if (!backend) {
        return false;
    }
    if (apertureBytes == 0 || apertureBytes > kGgttMaxApertureBytes) {
        return false;
    }
    if ((apertureBytes & (kGgttPageSize - 1ULL)) != 0) {
        return false;
    }
    if ((reservedLowBytes & (kGgttPageSize - 1ULL)) != 0) {
        return false;
    }
    if (reservedLowBytes >= apertureBytes) {
        return false;
    }
    if (gmadrBytes > apertureBytes) {
        return false;
    }

    fApertureBytes    = apertureBytes;
    fReservedLowBytes = reservedLowBytes;
    fGmadrBytes       = gmadrBytes;
    fBackend          = backend;
    fInitialized      = true;
    return true;
}

void IntelXeGGTT::reset() {
    for (size_t i = 0; i < kMaxGgttAllocations; ++i) {
        fAllocs[i] = {};
    }
    fBackend          = nullptr;
    fApertureBytes    = 0;
    fReservedLowBytes = 0;
    fGmadrBytes       = 0;
    fAllocatedBytes   = 0;
    fActiveCount      = 0;
    fNextAllocId      = 1;
    fInitialized      = false;
}

bool IntelXeGGTT::findFreeRegion(uint64_t sizeBytes, uint64_t alignBytes,
                                 uint64_t &outOffset) const {
    uint64_t candidate = fReservedLowBytes;
    const uint64_t alignMask = alignBytes - 1ULL;
    if (candidate & alignMask) {
        if (candidate > (UINT64_MAX - alignMask)) {
            return false;
        }
        candidate = (candidate + alignMask) & ~alignMask;
    }

    while (candidate <= fApertureBytes && sizeBytes <= (fApertureBytes - candidate)) {
        const uint64_t candidateEnd = candidate + sizeBytes;
        bool collided = false;
        uint64_t nextTry = candidateEnd;

        for (size_t i = 0; i < kMaxGgttAllocations; ++i) {
            if (!fAllocs[i].active) {
                continue;
            }
            const uint64_t allocStart = fAllocs[i].ggttOffset;
            const uint64_t allocEnd   = allocStart + fAllocs[i].sizeBytes;
            if (candidate < allocEnd && candidateEnd > allocStart) {
                collided = true;
                if (allocEnd > nextTry) {
                    nextTry = allocEnd;
                } else {
                    nextTry = allocEnd;
                }
                break;
            }
        }

        if (!collided) {
            outOffset = candidate;
            return true;
        }

        if (nextTry <= candidate) {
            return false;
        }
        if (nextTry & alignMask) {
            if (nextTry > (UINT64_MAX - alignMask)) {
                return false;
            }
            nextTry = (nextTry + alignMask) & ~alignMask;
        }
        candidate = nextTry;
    }

    return false;
}

bool IntelXeGGTT::allocateRange(uint64_t sizeBytes, uint64_t alignBytes, GgttRange &outRange) {
    outRange = {};
    if (!fInitialized || fActiveCount >= kMaxGgttAllocations) {
        return false;
    }
    if (sizeBytes == 0 || (sizeBytes & (kGgttPageSize - 1ULL)) != 0) {
        return false;
    }
    const uint64_t effAlign = (alignBytes == 0) ? kGgttPageSize : alignBytes;
    if (effAlign < kGgttPageSize || !isPowerOfTwo(effAlign)) {
        return false;
    }
    if (sizeBytes > fApertureBytes) {
        return false;
    }

    uint64_t offset = 0;
    if (!findFreeRegion(sizeBytes, effAlign, offset)) {
        return false;
    }

    size_t freeSlot = kMaxGgttAllocations;
    for (size_t i = 0; i < kMaxGgttAllocations; ++i) {
        if (!fAllocs[i].active) {
            freeSlot = i;
            break;
        }
    }
    if (freeSlot >= kMaxGgttAllocations) {
        return false;
    }

    GgttRange range {};
    range.allocId    = fNextAllocId++;
    range.ggttOffset = offset;
    range.sizeBytes  = sizeBytes;
    range.startEntry = static_cast<uint32_t>(offset >> kGgttPageShift);
    range.pageCount  = static_cast<uint32_t>(sizeBytes >> kGgttPageShift);
    range.inGmadr    = isCpuMappableViaGmadr(offset, sizeBytes);
    range.mapped     = false;
    range.active     = true;

    fAllocs[freeSlot] = range;
    ++fActiveCount;
    fAllocatedBytes += sizeBytes;
    outRange = range;
    return true;
}

bool IntelXeGGTT::mapContiguous(uint32_t allocId, uint64_t cpuPhysBase, GgttCachePolicy cache) {
    if (!fInitialized || !fBackend || !fBackend->isWritable()) {
        return false;
    }
    GgttRange *range = findMutableAllocation(allocId);
    if (!range) {
        return false;
    }
    if (cpuPhysBase == 0 || !isValidPhysAddr(cpuPhysBase)) {
        return false;
    }
    const uint64_t endOffset = range->sizeBytes - kGgttPageSize;
    if (cpuPhysBase > kTglMaxPhysAddr - endOffset) {
        return false;
    }

    // Mark the range as potentially mapped before the first PTE write. If a
    // later write or TLB flush fails, unmapAndFree() must still clear the entire
    // range before the allocation can be reused.
    range->mapped = true;
    for (uint32_t i = 0; i < range->pageCount; ++i) {
        const uint64_t pagePhys = cpuPhysBase + (static_cast<uint64_t>(i) << kGgttPageShift);
        uint64_t pte = 0;
        if (!encodePte(pagePhys, cache, true, pte) ||
            !fBackend->writePte(range->startEntry + i, pte)) {
            bool rollbackOk = true;
            for (uint32_t j = 0; j < i; ++j) {
                if (!fBackend->writePte(range->startEntry + j, 0ULL)) {
                    rollbackOk = false;
                }
            }
            if (i > 0 && !fBackend->flushTlb()) {
                rollbackOk = false;
            }
            if (rollbackOk) {
                range->mapped = false;
            }
            return false;
        }
    }

    if (!fBackend->flushTlb()) {
        return false;
    }
    return true;
}

bool IntelXeGGTT::mapPages(uint32_t allocId, const uint64_t *cpuPhysPages, size_t pageCount,
                           GgttCachePolicy cache) {
    if (!fInitialized || !fBackend || !fBackend->isWritable() || !cpuPhysPages) {
        return false;
    }
    GgttRange *range = findMutableAllocation(allocId);
    if (!range || pageCount != range->pageCount) {
        return false;
    }

    // Validate all physical pages before writing any PTE
    for (size_t i = 0; i < pageCount; ++i) {
        if (cpuPhysPages[i] == 0 || !isValidPhysAddr(cpuPhysPages[i])) {
            return false;
        }
    }

    // As with mapContiguous(), preserve the allocation as mapped/uncertain
    // until a full unmap and TLB flush have both succeeded.
    range->mapped = true;
    for (size_t i = 0; i < pageCount; ++i) {
        uint64_t pte = 0;
        if (!encodePte(cpuPhysPages[i], cache, true, pte) ||
            !fBackend->writePte(range->startEntry + static_cast<uint32_t>(i), pte)) {
            bool rollbackOk = true;
            for (size_t j = 0; j < i; ++j) {
                if (!fBackend->writePte(range->startEntry + static_cast<uint32_t>(j), 0ULL)) {
                    rollbackOk = false;
                }
            }
            if (i > 0 && !fBackend->flushTlb()) {
                rollbackOk = false;
            }
            if (rollbackOk) {
                range->mapped = false;
            }
            return false;
        }
    }

    if (!fBackend->flushTlb()) {
        return false;
    }
    return true;
}

bool IntelXeGGTT::unmapAndFree(uint32_t allocId) {
    if (!fInitialized || allocId == 0) {
        return false;
    }
    GgttRange *range = findMutableAllocation(allocId);
    if (!range) {
        return false;
    }

    if (range->mapped) {
        if (!fBackend || !fBackend->isWritable()) {
            return false;
        }
        for (uint32_t i = 0; i < range->pageCount; ++i) {
            if (!fBackend->writePte(range->startEntry + i, 0ULL)) {
                // Keep the allocation reserved; some PTEs may still be live.
                return false;
            }
        }
        if (!fBackend->flushTlb()) {
            // PTE writes may have landed, but stale translations are possible.
            // Keep the range and its backing memory pinned rather than reusing it.
            return false;
        }
        range->mapped = false;
    }

    if (fAllocatedBytes >= range->sizeBytes) {
        fAllocatedBytes -= range->sizeBytes;
    } else {
        fAllocatedBytes = 0;
    }
    if (fActiveCount > 0) {
        --fActiveCount;
    }
    *range = {};
    return true;
}

const GgttRange *IntelXeGGTT::findAllocation(uint32_t allocId) const {
    if (allocId == 0) {
        return nullptr;
    }
    for (size_t i = 0; i < kMaxGgttAllocations; ++i) {
        if (fAllocs[i].active && fAllocs[i].allocId == allocId) {
            return &fAllocs[i];
        }
    }
    return nullptr;
}

GgttRange *IntelXeGGTT::findMutableAllocation(uint32_t allocId) {
    if (allocId == 0) {
        return nullptr;
    }
    for (size_t i = 0; i < kMaxGgttAllocations; ++i) {
        if (fAllocs[i].active && fAllocs[i].allocId == allocId) {
            return &fAllocs[i];
        }
    }
    return nullptr;
}

bool IntelXeGGTT::isCpuMappableViaGmadr(uint64_t ggttOffset, uint64_t sizeBytes) const {
    if (ggttOffset == kInvalidGgttOffset || sizeBytes == 0) {
        return false;
    }
    if (ggttOffset > fGmadrBytes) {
        return false;
    }
    return sizeBytes <= (fGmadrBytes - ggttOffset);
}

} // namespace IntelXe
