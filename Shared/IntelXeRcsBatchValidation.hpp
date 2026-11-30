#pragma once

#include <stdint.h>

namespace IntelXe {

constexpr uint32_t kRcsMiNoop = 0x00000000U;
constexpr uint32_t kRcsMiBatchBufferEnd = 0x05000000U;
constexpr uint32_t kRcsMaxBatchDwords = 1024U;

constexpr uint32_t kRcsPipelineSelect3D      = 0x69040300U;
constexpr uint32_t kRcsPipeControl           = 0x7A000004U;
constexpr uint32_t kRcsStateBaseAddress       = 0x61010014U;
constexpr uint32_t kRcs3DStateVfTopology      = 0x784B0000U;
constexpr uint32_t kRcs3DStateVertexBuffers   = 0x78080003U;
constexpr uint32_t kRcs3DStateVertexElements  = 0x78090001U;
constexpr uint32_t kRcs3DStateVs              = 0x78100007U;
constexpr uint32_t kRcs3DStateClip            = 0x78120002U;
constexpr uint32_t kRcs3DStateSf              = 0x78130002U;
constexpr uint32_t kRcs3DStateWm              = 0x78140000U;
constexpr uint32_t kRcs3DStateSbe             = 0x781F0004U;
constexpr uint32_t kRcs3DStatePs              = 0x7820000AU;
constexpr uint32_t kRcs3DStatePsExtra         = 0x784F0000U;
constexpr uint32_t kRcs3DStateViewport       = 0x78210000U;
constexpr uint32_t kRcs3DStateBlendPointers   = 0x78240000U;
constexpr uint32_t kRcs3DStateBindingTablePs  = 0x782A0000U;
constexpr uint32_t kRcs3DStateUrbVs           = 0x78300000U;
constexpr uint32_t kRcs3DStateUrbHs           = 0x78310000U;
constexpr uint32_t kRcs3DStateUrbDs           = 0x78320000U;
constexpr uint32_t kRcs3DStateUrbGs           = 0x78330000U;
constexpr uint32_t kRcs3DStateDepthBuffer     = 0x78050006U;
constexpr uint32_t kRcs3DStateRaster          = 0x78500003U;
constexpr uint32_t kRcs3DPrimitive            = 0x7B000005U;

inline uint32_t getRcsAllowedPacketDwordCount(uint32_t header) {
    switch (header) {
        case kRcsMiNoop: return 1U;
        case kRcsPipelineSelect3D: return 1U;
        case kRcsPipeControl: return 6U;
        case kRcsStateBaseAddress: return 22U;
        case kRcs3DStateVfTopology: return 2U;
        case kRcs3DStateVertexBuffers: return 5U;
        case kRcs3DStateVertexElements: return 3U;
        case kRcs3DStateVs: return 9U;
        case kRcs3DStateClip: return 4U;
        case kRcs3DStateSf: return 4U;
        case kRcs3DStateWm: return 2U;
        case kRcs3DStateSbe: return 6U;
        case kRcs3DStatePs: return 12U;
        case kRcs3DStatePsExtra: return 2U;
        case kRcs3DStateViewport: return 2U;
        case kRcs3DStateBlendPointers: return 2U;
        case kRcs3DStateBindingTablePs: return 2U;
        case kRcs3DStateUrbVs:
        case kRcs3DStateUrbHs:
        case kRcs3DStateUrbDs:
        case kRcs3DStateUrbGs: return 2U;
        case kRcs3DStateDepthBuffer: return 8U;
        case kRcs3DStateRaster: return 5U;
        case kRcs3DPrimitive: return 7U;
        default: return 0U;
    }
}

// Accept only the packet subset emitted by the current Gen12 pipeline builder.
// In particular, MI_LOAD_REGISTER_IMM, batch-buffer chaining, arbitrary MI
// memory writes, and unknown opcodes are rejected before reaching the GPU.
inline bool validateRcsBatchCommands(const uint32_t *dwords, uint32_t dwordCount) {
    if (!dwords || dwordCount == 0U || dwordCount > kRcsMaxBatchDwords) {
        return false;
    }

    uint32_t offset = 0U;
    while (offset < dwordCount) {
        const uint32_t header = dwords[offset];
        const uint32_t packetDwords = getRcsAllowedPacketDwordCount(header);
        if (packetDwords == 0U || packetDwords > (dwordCount - offset)) {
            return false;
        }

        // The driver appends its own completion fence. User PIPE_CONTROL
        // packets are therefore limited to a cache-flush-only form with no
        // post-sync memory write and no caller-selected destination address.
        if (header == kRcsPipeControl &&
            (dwords[offset + 1U] != 0x00101020U ||
             dwords[offset + 2U] != 0U ||
             dwords[offset + 3U] != 0U ||
             dwords[offset + 4U] != 0U ||
             dwords[offset + 5U] != 0U)) {
            return false;
        }

        // The current Metal path owns a single 64 KB state heap at 48 MB.
        // Do not let a caller redirect state fetches into arbitrary PPGTT VAs.
        if (header == kRcsStateBaseAddress &&
            (dwords[offset + 1U] != 0x0300C011U || dwords[offset + 2U] != 0U ||
             dwords[offset + 3U] != 0x00010000U ||
             dwords[offset + 4U] != 0x03000011U || dwords[offset + 5U] != 0U ||
             dwords[offset + 6U] != 0x03004011U || dwords[offset + 7U] != 0U ||
             dwords[offset + 8U] != 0x00000011U || dwords[offset + 9U] != 0U ||
             dwords[offset + 10U] != 0x03008011U || dwords[offset + 11U] != 0U ||
             dwords[offset + 12U] != 0x00004001U ||
             dwords[offset + 13U] != 0x00004001U ||
             dwords[offset + 14U] != 0x00000001U ||
             dwords[offset + 15U] != 0x00004001U ||
             dwords[offset + 16U] != 0U || dwords[offset + 17U] != 0U ||
             dwords[offset + 18U] != 0U ||
             dwords[offset + 19U] != 0U || dwords[offset + 20U] != 0U ||
             dwords[offset + 21U] != 0U)) {
            return false;
        }

        offset += packetDwords;
    }
    return offset == dwordCount;
}


inline bool getRcsBatchPayloadDwordCount(const uint32_t *dwords,
                                        uint32_t dwordCount,
                                        uint32_t &outPayloadDwords) {
    outPayloadDwords = 0U;
    if (!dwords || dwordCount == 0U || dwordCount > kRcsMaxBatchDwords) {
        return false;
    }

    uint32_t payloadCount = dwordCount;
    if (dwords[payloadCount - 1U] == kRcsMiBatchBufferEnd) {
        --payloadCount;
    } else if (payloadCount >= 2U &&
               dwords[payloadCount - 2U] == kRcsMiBatchBufferEnd &&
               dwords[payloadCount - 1U] == kRcsMiNoop) {
        payloadCount -= 2U;
    }

    if (payloadCount == 0U) {
        return false;
    }
    outPayloadDwords = payloadCount;
    return true;
}

// RCS submission appends MI_STORE_DATA_IMM (4 DWORDs), PIPE_CONTROL
// (6 DWORDs), and at most one alignment NOOP to the copied payload.
inline bool getRcsBatchRingDwordCount(uint32_t payloadDwordCount,
                                      uint32_t ringCapacityDwords,
                                      uint32_t &outRingDwords) {
    outRingDwords = 0U;
    if (payloadDwordCount == 0U ||
        payloadDwordCount > kRcsMaxBatchDwords ||
        ringCapacityDwords < 10U) {
        return false;
    }

    uint32_t required = payloadDwordCount + 10U;
    if ((required & 1U) != 0U) {
        ++required;
    }
    if (required > ringCapacityDwords) {
        return false;
    }
    outRingDwords = required;
    return true;
}

} // namespace IntelXe
