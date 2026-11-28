#pragma once

#ifdef KERNEL
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#endif
#include <stdint.h>
#include "../Shared/IntelXeTypes.hpp"

namespace IntelXe {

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
// Read-only MMIO diagnostic accessor for BAR0 (GTTMMADR: 0..2 MB MMIO region).
// No write methods exist by design.
class IntelXeMMIO {
public:
    IntelXeMMIO() = default;
    ~IntelXeMMIO();

    IntelXeMMIO(const IntelXeMMIO &) = delete;
    IntelXeMMIO &operator=(const IntelXeMMIO &) = delete;

    bool mapBar0(IOPCIDevice *pciDevice);
    void unmap();

    bool isMapped() const { return fBar0Map != nullptr && fMmioBase != 0; }
    uint64_t mappedLength() const { return fMappedLength; }

    bool read32(uint32_t offset, uint32_t &outValue) const;
    bool captureDisplaySnapshot(DisplayEngineSnapshot &outSnapshot) const;
    static void logDisplaySnapshot(const DisplayEngineSnapshot &snap);

private:
    IOMemoryMap *fBar0Map      = nullptr;
    uintptr_t    fMmioBase     = 0;
    uint64_t     fMappedLength = 0;
    uint64_t     fMmioLimit    = 0;

    static bool isAllowedReadOnlyDisplayReg(uint32_t offset);
    static void decodeAndValidate(DisplayEngineSnapshot &snap);
};
#endif

} // namespace IntelXe
