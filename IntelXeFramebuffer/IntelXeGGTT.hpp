#pragma once

#include <stdint.h>
#include <stddef.h>
#include "Shared/IntelXeConstants.hpp"

namespace IntelXe {

class IntelXeMMIO;

// Tiger Lake Gen12 GGTT architectural constants (Intel PRM / Linux i915 intel_ggtt.c)
constexpr uint64_t kGgttPageSize          = 4096ULL;
constexpr uint32_t kGgttPageShift         = 12U;
constexpr uint64_t kGgttPteSize           = 8ULL; // 64-bit PTE
constexpr uint64_t kGgttMaxApertureBytes  = 4ULL * 1024ULL * 1024ULL * 1024ULL; // 4 GB VA space
constexpr uint32_t kGgttMaxEntryCount     = static_cast<uint32_t>(kGgttSize / kGgttPteSize); // 1,048,576 entries
constexpr uint64_t kInvalidGgttOffset     = ~0ULL;

// Tiger Lake-U client CPU physical address width (39-bit = 512 GB)
constexpr uint32_t kTglPhysAddrBits       = 39U;
constexpr uint64_t kTglMaxPhysAddr        = (1ULL << kTglPhysAddrBits) - 1ULL; // 0x7FFFFFFFFFULL
constexpr uint64_t kGgttPteAddrMask       = 0x0000007FFFFFF000ULL;           // Bits [38:12]

// 64-bit Gen8..Gen12 GGTT PTE bitfields
constexpr uint64_t kGgttPteValidBit       = (1ULL << 0);
constexpr uint64_t kGgttPtePatBit0        = (1ULL << 3); // PWT
constexpr uint64_t kGgttPtePatBit1        = (1ULL << 4); // PCD
constexpr uint64_t kGgttPtePatBit2        = (1ULL << 7); // PAT
constexpr uint64_t kGgttPtePatMask        = kGgttPtePatBit0 | kGgttPtePatBit1 | kGgttPtePatBit2;
constexpr uint64_t kGgttPteKnownFlagsMask = kGgttPteValidBit | kGgttPtePatMask;

constexpr size_t   kMaxGgttAllocations    = 128;

// Cache policy abstraction mapped to PTE PAT index bits [7, 4, 3].
// Exact hardware PPAT table programming is firmware/driver-dependent until MMIO readback.
enum class GgttCachePolicy : uint8_t {
    Uncached     = 0, // PAT index 0 (recommended for display scanout)
    WriteCombine = 1, // PAT index 1
    WriteThrough = 2, // PAT index 2
    WriteBack    = 3  // PAT index 3
};

struct DecodedGgttPte {
    uint64_t rawPte         = 0;
    uint64_t physAddr       = 0;
    uint8_t  patIndex       = 0;
    bool     valid          = false;
    bool     hasReservedSet = false;
};

struct GgttRange {
    uint32_t allocId    = 0;
    uint64_t ggttOffset = kInvalidGgttOffset; // GPU GGTT offset (NOT CPU physical, NOT BAR2)
    uint64_t sizeBytes  = 0;
    uint32_t startEntry = 0;
    uint32_t pageCount  = 0;
    bool     inGmadr    = false; // True only if ggttOffset + sizeBytes <= BAR2 GMADR size
    bool     mapped     = false;
    bool     active     = false;
};

// Abstract GGTT hardware/mock PTE backend (protected non-virtual dtor avoids __ZdlPv).
class IGgttBackend {
public:
    virtual bool isWritable() const = 0;
    virtual bool writePte(uint32_t entryIndex, uint64_t pteValue) = 0;
    virtual bool readPte(uint32_t entryIndex, uint64_t &outPte) const = 0;
    virtual bool flushTlb() = 0;

protected:
    ~IGgttBackend() = default;
};

// Hardware GGTT backend: strictly read-only by default; opt-in via attachMmio + setHardwareEnabled(true).
class IntelXeHardwareGgttBackend final : public IGgttBackend {
public:
    IntelXeHardwareGgttBackend() = default;
    ~IntelXeHardwareGgttBackend() = default;

    void setHardwareEnabled(bool enabled) { fHardwareEnabled = enabled; }
#ifdef KERNEL
    void attachMmio(IntelXeMMIO *mmio) { fMmio = mmio; }
#endif

    bool isWritable() const override;
    bool writePte(uint32_t entryIndex, uint64_t pteValue) override;
    bool readPte(uint32_t entryIndex, uint64_t &outPte) const override;
    bool flushTlb() override;

private:
#ifdef KERNEL
    IntelXeMMIO *fMmio = nullptr;
#endif
    bool fHardwareEnabled = false;
};

// Mock GGTT backend for host unit tests (stores a bounded window of PTEs in RAM).
class MockGgttBackend final : public IGgttBackend {
public:
    static constexpr size_t kMaxMockEntries = 4096;

    MockGgttBackend() = default;
    ~MockGgttBackend() = default;

    bool isWritable() const override { return fWritable; }
    bool writePte(uint32_t entryIndex, uint64_t pteValue) override;
    bool readPte(uint32_t entryIndex, uint64_t &outPte) const override;
    bool flushTlb() override;

    void setWritable(bool writable) { fWritable = writable; }
    void setBaseEntry(uint32_t baseEntry) { fBaseEntry = baseEntry; }
    uint32_t writeCount() const { return fWriteCount; }
    uint32_t flushCount() const { return fFlushCount; }
    void reset();

private:
    uint64_t fPtes[kMaxMockEntries] {};
    uint32_t fBaseEntry  = 0;
    uint32_t fWriteCount = 0;
    uint32_t fFlushCount = 0;
    bool     fWritable   = true;
};

// Global Graphics Translation Table (GGTT) address-space & PTE manager.
// Strictly separates GGTT offset (GPU VA) from CPU physical address and BAR2 GMADR offset.
class IntelXeGGTT {
public:
    IntelXeGGTT() = default;
    ~IntelXeGGTT() = default;

    IntelXeGGTT(const IntelXeGGTT &) = delete;
    IntelXeGGTT &operator=(const IntelXeGGTT &) = delete;

    // Pure PTE encode/decode/validation helpers
    static bool isValidPhysAddr(uint64_t physAddr, uint8_t physAddrBits = kTglPhysAddrBits);
    static uint8_t patIndexForPolicy(GgttCachePolicy policy);
    static bool encodePte(uint64_t physAddr, GgttCachePolicy cache, bool valid,
                          uint64_t &outPte, uint8_t physAddrBits = kTglPhysAddrBits);
    static DecodedGgttPte decodePte(uint64_t rawPte, uint8_t physAddrBits = kTglPhysAddrBits);

    bool initialize(uint64_t apertureBytes, uint64_t reservedLowBytes,
                    uint64_t gmadrBytes, IGgttBackend *backend);
    void reset();

    bool isInitialized() const { return fInitialized; }
    uint64_t apertureBytes() const { return fApertureBytes; }
    uint64_t reservedLowBytes() const { return fReservedLowBytes; }
    uint64_t gmadrBytes() const { return fGmadrBytes; }
    uint64_t allocatedBytes() const { return fAllocatedBytes; }
    size_t activeAllocationCount() const { return fActiveCount; }

    bool allocateRange(uint64_t sizeBytes, uint64_t alignBytes, GgttRange &outRange);
    bool mapContiguous(uint32_t allocId, uint64_t cpuPhysBase, GgttCachePolicy cache);
    bool mapPages(uint32_t allocId, const uint64_t *cpuPhysPages, size_t pageCount,
                  GgttCachePolicy cache);
    bool unmapAndFree(uint32_t allocId);

    const GgttRange *findAllocation(uint32_t allocId) const;
    bool isCpuMappableViaGmadr(uint64_t ggttOffset, uint64_t sizeBytes) const;

private:
    GgttRange *findMutableAllocation(uint32_t allocId);
    bool findFreeRegion(uint64_t sizeBytes, uint64_t alignBytes, uint64_t &outOffset) const;
    static bool isPowerOfTwo(uint64_t val);

    GgttRange     fAllocs[kMaxGgttAllocations] {};
    IGgttBackend *fBackend         = nullptr;
    uint64_t      fApertureBytes   = 0;
    uint64_t      fReservedLowBytes = 0;
    uint64_t      fGmadrBytes      = 0;
    uint64_t      fAllocatedBytes  = 0;
    size_t        fActiveCount     = 0;
    uint32_t      fNextAllocId     = 1;
    bool          fInitialized     = false;
};

} // namespace IntelXe
