#pragma once

#include <stdint.h>

namespace IntelXe {

struct PciResourceInfo {
    uint64_t physAddr;
    uint64_t size;
    bool     present;
};

struct GpuIdentity {
    uint16_t vendorId;
    uint16_t deviceId;
    uint8_t  revisionId;
    uint16_t subsystemVendorId;
    uint16_t subsystemDeviceId;
    uint32_t classCode;
};

enum class ParamStatus : uint8_t {
    Unavailable = 0,  // Register could not be read or returned 0xFFFFFFFF
    Ok,               // Read and decoded with confirmed semantics
    Unconfirmed,      // Read succeeded, but hardware encoding is unconfirmed/unknown
    Suspicious,       // Plausible/valid in some configs (e.g. GGTT=0), requires further verification
    Inconsistent      // Contradicts other registers or changed during capture
};

enum class SnapshotIntegrity : uint8_t {
    Unavailable = 0,
    Valid,
    Partial,
    Inconsistent
};

template <typename T>
struct TrackedValue {
    T           value {};
    ParamStatus status = ParamStatus::Unavailable;
};

enum class PixelFormatKind : uint8_t {
    Unknown = 0,
    YUV422,
    NV12,
    XRGB2101010,
    XRGB8888,
    Other
};

enum class TilingMode : uint8_t {
    Unknown = 0,
    Linear,
    XTiled,
    YTiled,
    Other
};

enum class DisplayModeKind : uint8_t {
    Unknown = 0,
    Hdmi,
    Dvi,
    DpSst,
    DpMst,
    Other
};

struct XeRcsTransactionWire {
    uint64_t surfaceStateUserPtr;
    uint32_t surfaceStateSize;
    uint32_t patchStateBaseAddresses; // 1 = patch STATE_BASE_ADDRESS in command stream
    uint64_t dynamicStateUserPtr;
    uint32_t dynamicStateSize;
    uint32_t reserved0;
    uint64_t instructionUserPtr;
    uint32_t instructionSize;
    uint32_t reserved1;
    uint64_t generalStateUserPtr;
    uint32_t generalStateSize;
    uint32_t reserved2;
    uint64_t commandsUserPtr;
    uint32_t commandByteSize;
    uint32_t flags; // bit 0: GPGPU workload
};

struct XeTransactionResultWire {
    uint64_t gpuStartNs;
    uint64_t gpuEndNs;
    uint64_t submitSeq;
    uint32_t status;
    uint32_t reserved;
};

} // namespace IntelXe
