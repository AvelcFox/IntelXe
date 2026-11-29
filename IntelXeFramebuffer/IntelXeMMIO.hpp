#pragma once

#ifdef KERNEL
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#endif
#include <stdint.h>
#include "../Shared/IntelXeTypes.hpp"

namespace IntelXe {

// Abstract MMIO register accessor (protected non-virtual dtor avoids __ZdlPv).
class IMmioAccessor {
public:
    virtual bool read32(uint32_t offset, uint32_t &outValue) const = 0;
    virtual bool write32(uint32_t offset, uint32_t value) = 0;
    virtual bool isWritable() const = 0;

protected:
    ~IMmioAccessor() = default;
};

struct DisplayEngineSnapshot {
    // Raw register values
    uint32_t rawTransConfA       = 0;
    uint32_t rawTransDdiFuncCtlA = 0;
    uint32_t rawPlaneCtlA        = 0;
    uint32_t rawPlaneStrideA     = 0;
    uint32_t rawPlaneSizeA       = 0;
    uint32_t rawPlaneSurfA       = 0;
    uint32_t rawDdiBufCtlA       = 0;

    // Decoded tracked parameters (never use unverified defaults as valid)
    TrackedValue<bool>            transcoderEnabled {};
    TrackedValue<bool>            planeEnabled {};
    TrackedValue<bool>            ddiEnabled {};
    TrackedValue<DisplayModeKind> displayMode {};
    TrackedValue<uint32_t>        planeWidth {};
    TrackedValue<uint32_t>        planeHeight {};
    TrackedValue<uint32_t>        planeStride {};      // Raw stride units from PLANE_STRIDE_A
    TrackedValue<uint32_t>        bytesPerRow {};      // Computed only when format + tiling + stride are confirmed
    TrackedValue<PixelFormatKind> pixelFormat {};
    TrackedValue<TilingMode>      tilingMode {};
    TrackedValue<uint32_t>        surfaceAddress {};   // GGTT offset (NOT physical RAM address)

    bool              changedDuringCapture = false;
    SnapshotIntegrity integrity            = SnapshotIntegrity::Unavailable;
};

#ifdef KERNEL
// MMIO accessor for BAR0 (GTTMMADR: 0..2 MB MMIO, 8..16 MB GGTT).
// Strictly read-only by default; opt-in writes require explicit activation and allowlist check.
class IntelXeMMIO final : public IMmioAccessor {
public:
    IntelXeMMIO() = default;
    ~IntelXeMMIO();

    IntelXeMMIO(const IntelXeMMIO &) = delete;
    IntelXeMMIO &operator=(const IntelXeMMIO &) = delete;

    bool mapBar0(IOPCIDevice *pciDevice);
    bool enableWritableBar0(IOPCIDevice *pciDevice);
    void unmap();

    bool isMapped() const { return fBar0Map != nullptr && fMmioBase != 0; }
    bool isMappedWritable() const { return fMappedWritable && fBar0RwMap != nullptr && fMmioRwBase != 0; }
    uint64_t mappedLength() const { return fMappedLength; }

    void setHardwareWritesEnabled(bool enabled) { fWritesEnabled = enabled; }
    bool isWritable() const override { return fWritesEnabled && isMappedWritable(); }

    bool read32(uint32_t offset, uint32_t &outValue) const override;
    bool write32(uint32_t offset, uint32_t value) override;
    bool writeGgttPte64(uint32_t entryIndex, uint64_t pteValue);
    bool readGgttPte64(uint32_t entryIndex, uint64_t &outPte) const;

    bool captureDisplaySnapshot(DisplayEngineSnapshot &outSnapshot) const;
    static void logDisplaySnapshot(const DisplayEngineSnapshot &snap);

private:
    IOMemoryMap *fBar0Map        = nullptr;
    uintptr_t    fMmioBase       = 0;
    IOMemoryMap *fBar0RwMap      = nullptr;
    uintptr_t    fMmioRwBase     = 0;
    uint64_t     fMappedLength   = 0;
    uint64_t     fRwMappedLength = 0;
    uint64_t     fMmioLimit      = 0;
    bool         fMappedWritable = false;
    bool         fWritesEnabled  = false;

    static bool isAllowedReadOnlyDisplayReg(uint32_t offset);
    static bool isAllowedHardwareScanoutReg(uint32_t offset);
    static void decodeAndValidate(DisplayEngineSnapshot &snap);
};
#endif

} // namespace IntelXe
