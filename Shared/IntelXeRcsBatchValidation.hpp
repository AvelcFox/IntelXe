#pragma once

#include <stdint.h>

namespace IntelXe {

constexpr uint32_t kRcsMiNoop = 0x00000000U;
constexpr uint32_t kRcsMiBatchBufferEnd = 0x05000000U;
constexpr uint32_t kRcsMaxBatchDwords = 1024U;

constexpr uint32_t kRcsPipelineSelect3D      = 0x69040300U;
constexpr uint32_t kRcsPipelineSelectMedia   = 0x69040301U;
constexpr uint32_t kRcsPipelineSelectGpgpu   = 0x69040302U;
constexpr uint32_t kRcsMediaVfeState         = 0x70000007U;
constexpr uint32_t kRcsMediaCurbeLoad        = 0x70010002U;
constexpr uint32_t kRcsMediaIdLoad           = 0x70020002U;
constexpr uint32_t kRcsMediaStateFlush       = 0x70040000U;
constexpr uint32_t kRcsGpgpuWalker           = 0x7105000DU;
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
constexpr uint32_t kRcs3DStateViewportCc     = 0x78230000U;
constexpr uint32_t kRcs3DStateScissorPtrs    = 0x780F0000U;
constexpr uint32_t kRcs3DStatePsBlend        = 0x784D0000U;
constexpr uint32_t kRcs3DStateBlendPointers   = 0x78240000U;
constexpr uint32_t kRcs3DStateBindingTablePs  = 0x782A0000U;
constexpr uint32_t kRcs3DStateUrbVs           = 0x78300000U;
constexpr uint32_t kRcs3DStateUrbHs           = 0x78310000U;
constexpr uint32_t kRcs3DStateUrbDs           = 0x78320000U;
constexpr uint32_t kRcs3DStateUrbGs           = 0x78330000U;
constexpr uint32_t kRcs3DStateDepthBuffer     = 0x78050006U;
constexpr uint32_t kRcs3DStateRaster          = 0x78500003U;
constexpr uint32_t kRcs3DStateWmDepthStencil  = 0x78480002U;
constexpr uint32_t kRcs3DStateVfInstancing    = 0x78490001U;
constexpr uint32_t kRcs3DStateVfSgvs          = 0x784A0000U;
constexpr uint32_t kRcs3DStatePrimReplication = 0x786C0001U;
constexpr uint32_t kRcs3DStateVfStatistics    = 0x780B0001U;
constexpr uint32_t kRcs3DStatePushConstVs     = 0x79120000U;
constexpr uint32_t kRcs3DStatePushConstHs     = 0x79130000U;
constexpr uint32_t kRcs3DStatePushConstDs     = 0x79140000U;
constexpr uint32_t kRcs3DStatePushConstGs     = 0x79150000U;
constexpr uint32_t kRcs3DStatePushConstPs     = 0x79160000U;
constexpr uint32_t kRcs3DStateBtPoolAlloc     = 0x79190002U;
constexpr uint32_t kRcs3DStateHs              = 0x781B0005U;
constexpr uint32_t kRcs3DStateTe              = 0x781C0003U;
constexpr uint32_t kRcs3DStateDs              = 0x781D0009U;
constexpr uint32_t kRcs3DStateGs              = 0x78110008U;
constexpr uint32_t kRcs3DStateStreamout       = 0x781E0003U;
constexpr uint32_t kRcs3DStateMultisample     = 0x780D0000U;
constexpr uint32_t kRcs3DStateSampleMask      = 0x78180000U;
constexpr uint32_t kRcs3DPrimitive            = 0x7B000005U;

inline uint32_t getRcsAllowedPacketDwordCount(uint32_t header) {
    switch (header) {
        case kRcsMiNoop: return 1U;
        case kRcsPipelineSelect3D:
        case kRcsPipelineSelectMedia:
        case kRcsPipelineSelectGpgpu: return 1U;
        case kRcsMediaVfeState: return 9U;
        case kRcsMediaCurbeLoad: return 4U;
        case kRcsMediaIdLoad: return 4U;
        case kRcsMediaStateFlush: return 2U;
        case kRcsGpgpuWalker: return 15U;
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
        case kRcs3DStateViewportCc: return 2U;
        case kRcs3DStateScissorPtrs: return 2U;
        case kRcs3DStatePsBlend: return 2U;
        case kRcs3DStateBlendPointers: return 2U;
        case kRcs3DStateBindingTablePs: return 2U;
        case kRcs3DStateUrbVs:
        case kRcs3DStateUrbHs:
        case kRcs3DStateUrbDs:
        case kRcs3DStateUrbGs: return 2U;
        case kRcs3DStateDepthBuffer: return 8U;
        case kRcs3DStateRaster: return 5U;
        case kRcs3DStateWmDepthStencil: return 4U;
        case kRcs3DStateVfInstancing: return 3U;
        case kRcs3DStateVfSgvs: return 2U;
        case kRcs3DStatePrimReplication: return 3U;
        case kRcs3DStateVfStatistics: return 1U;
        case kRcs3DStatePushConstVs:
        case kRcs3DStatePushConstHs:
        case kRcs3DStatePushConstDs:
        case kRcs3DStatePushConstGs:
        case kRcs3DStatePushConstPs: return 2U;
        case kRcs3DStateBtPoolAlloc: return 4U;
        case kRcs3DStateHs: return 7U;
        case kRcs3DStateTe: return 5U;
        case kRcs3DStateDs: return 11U;
        case kRcs3DStateGs: return 10U;
        case kRcs3DStateStreamout: return 5U;
        case kRcs3DStateMultisample: return 2U;
        case kRcs3DStateSampleMask: return 2U;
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
        if (header == kRcsStateBaseAddress) {
            const bool is3dSba =
                (dwords[offset + 1U] == 0x0300C011U && dwords[offset + 2U] == 0U &&
                 dwords[offset + 3U] == 0x00010000U &&
                 dwords[offset + 4U] == 0x03000011U && dwords[offset + 5U] == 0U &&
                 dwords[offset + 6U] == 0x03004011U && dwords[offset + 7U] == 0U &&
                 dwords[offset + 8U] == 0x00000011U && dwords[offset + 9U] == 0U &&
                 dwords[offset + 10U] == 0x03008011U && dwords[offset + 11U] == 0U &&
                 dwords[offset + 12U] == 0x00004001U &&
                 dwords[offset + 13U] == 0x00004001U &&
                 dwords[offset + 14U] == 0x00000001U &&
                 dwords[offset + 15U] == 0x00004001U &&
                 dwords[offset + 16U] == 0U && dwords[offset + 17U] == 0U &&
                 dwords[offset + 18U] == 0U &&
                 dwords[offset + 19U] == 0U && dwords[offset + 20U] == 0U &&
                 dwords[offset + 21U] == 0U);
            const bool isGpgpuSba =
                (dwords[offset + 1U] == 0x0300C011U && dwords[offset + 2U] == 0U &&
                 dwords[offset + 3U] == 0x00010000U &&
                 dwords[offset + 4U] == 0x03000011U && dwords[offset + 5U] == 0U &&
                 dwords[offset + 6U] == 0x03004011U && dwords[offset + 7U] == 0U &&
                 dwords[offset + 8U] == 0x00000000U && dwords[offset + 9U] == 0U &&
                 dwords[offset + 10U] == 0x03008011U && dwords[offset + 11U] == 0U &&
                 dwords[offset + 12U] == 0xFFFFF001U &&
                 dwords[offset + 13U] == 0xFFFFF001U &&
                 dwords[offset + 14U] == 0xFFFFF001U &&
                 dwords[offset + 15U] == 0xFFFFF001U &&
                 dwords[offset + 16U] == 0U && dwords[offset + 17U] == 0U &&
                 dwords[offset + 18U] == 0U &&
                 dwords[offset + 19U] == 0U && dwords[offset + 20U] == 0U &&
                 dwords[offset + 21U] == 0U);
            if (!is3dSba && !isGpgpuSba) {
                return false;
            }
        }

        // Keep the first hardware renderer deliberately narrow: one known
        // Tiger Lake shader pair, fixed raster state, and one 3-vertex triangle.
        // This avoids allowing user batches to point EU execution at arbitrary
        // PPGTT memory or configure untested thread/URB state.
        switch (header) {
            case kRcs3DStateVfTopology:
                if (dwords[offset + 1U] != 4U) return false; // TRIANGLE_LIST only
                break;
            case kRcs3DStateVertexBuffers: {
                const uint64_t address = static_cast<uint64_t>(dwords[offset + 2U]) |
                                         (static_cast<uint64_t>(dwords[offset + 3U]) << 32U);
                const uint32_t pitch = dwords[offset + 1U] & 0x0FFFU;
                const uint32_t allowedFlags = (1U << 16) | (1U << 14);
                if (pitch == 0U || (dwords[offset + 1U] & ~0x0FFFU) != allowedFlags ||
                    address == 0ULL || (address & 0x3ULL) != 0ULL ||
                    address >= 0x40000000ULL || dwords[offset + 4U] == 0U ||
                    dwords[offset + 4U] > 0x01000000U) {
                    return false;
                }
                break;
            }
            case kRcs3DStateVertexElements:
                if (dwords[offset + 1U] != 0x04000000U ||
                    dwords[offset + 2U] != 0x11110000U) return false;
                break;
            case kRcs3DStateVs:
                if (dwords[offset + 1U] != 0U || dwords[offset + 2U] != 0U ||
                    dwords[offset + 3U] != 0U || dwords[offset + 4U] != 0U ||
                    dwords[offset + 5U] != 0U || dwords[offset + 6U] != 0x00200800U ||
                    dwords[offset + 7U] != 0x7E000003U || dwords[offset + 8U] != 0U) {
                    return false;
                }
                break;
            case kRcs3DStateClip:
                if (dwords[offset + 1U] != 0U || dwords[offset + 2U] != 0x80000000U ||
                    dwords[offset + 3U] != 0U) return false;
                break;
            case kRcs3DStateSf:
                if (dwords[offset + 1U] != 2U || dwords[offset + 2U] != 0U ||
                    dwords[offset + 3U] != 0U) return false;
                break;
            case kRcs3DStateWm:
                if (dwords[offset + 1U] != 0U) return false;
                break;
            case kRcs3DStateSbe:
                if (dwords[offset + 1U] != 0x00400810U ||
                    dwords[offset + 2U] != 0U || dwords[offset + 3U] != 0U ||
                    dwords[offset + 4U] != 0U || dwords[offset + 5U] != 0U) return false;
                break;
            case kRcs3DStatePs:
                if ((dwords[offset + 1U] != 0x00000100U &&
                     dwords[offset + 1U] != 0x00000200U) ||
                    dwords[offset + 2U] != 0U || dwords[offset + 3U] != 0U ||
                    dwords[offset + 4U] != 0U || dwords[offset + 5U] != 0U ||
                    dwords[offset + 6U] != 0x1F800002U ||
                    dwords[offset + 7U] != 0U || dwords[offset + 8U] != 0U ||
                    dwords[offset + 9U] != 0U || dwords[offset + 10U] != 0U ||
                    dwords[offset + 11U] != 0U) return false;
                break;
            case kRcs3DStatePsExtra:
                if (dwords[offset + 1U] != 0x80000000U) return false;
                break;
            case kRcs3DStateViewport:
                if (dwords[offset + 1U] != 0U) return false;
                break;
            case kRcs3DStateViewportCc:
                if (dwords[offset + 1U] != 0x00C0U) return false;
                break;
            case kRcs3DStateScissorPtrs:
                if (dwords[offset + 1U] != 0x0100U) return false;
                break;
            case kRcs3DStatePsBlend:
                if (dwords[offset + 1U] != 0U) return false;
                break;
            case kRcs3DStateBlendPointers:
                if (dwords[offset + 1U] != 0x41U) return false;
                break;
            case kRcs3DStateBindingTablePs:
                if (dwords[offset + 1U] != 0U) return false;
                break;
            case kRcs3DStateUrbVs:
                if (dwords[offset + 1U] != 0x04010040U) return false;
                break;
            case kRcs3DStateUrbHs:
            case kRcs3DStateUrbDs:
            case kRcs3DStateUrbGs:
                if (dwords[offset + 1U] != 0x08000000U) return false;
                break;
            case kRcs3DStateDepthBuffer:
                if (dwords[offset + 1U] != 0xE0000000U ||
                    dwords[offset + 2U] != 0U || dwords[offset + 3U] != 0U ||
                    dwords[offset + 4U] != 0U || dwords[offset + 5U] != 0U ||
                    dwords[offset + 6U] != 0U || dwords[offset + 7U] != 0U) return false;
                break;
            case kRcs3DStateRaster:
                if (dwords[offset + 1U] != 0U || dwords[offset + 2U] != 0U ||
                    dwords[offset + 3U] != 0U || dwords[offset + 4U] != 0U) return false;
                break;
            case kRcs3DStateWmDepthStencil:
            case kRcs3DStateBtPoolAlloc:
                if (dwords[offset + 1U] != 0U || dwords[offset + 2U] != 0U ||
                    dwords[offset + 3U] != 0U) return false;
                break;
            case kRcs3DStatePrimReplication:
                if (dwords[offset + 1U] != 0U || dwords[offset + 2U] != (1U << 16)) return false;
                break;
            case kRcs3DStatePushConstVs:
            case kRcs3DStatePushConstHs:
            case kRcs3DStatePushConstDs:
            case kRcs3DStatePushConstGs:
            case kRcs3DStatePushConstPs:
                if (dwords[offset + 1U] != 0U) return false;
                break;
            case kRcs3DStateHs:
            case kRcs3DStateTe:
            case kRcs3DStateDs:
            case kRcs3DStateGs:
            case kRcs3DStateStreamout:
            case kRcs3DStateMultisample:
            case kRcs3DStateVfInstancing:
            case kRcs3DStateVfSgvs:
                for (uint32_t j = 1U; j < packetDwords; ++j) {
                    if (dwords[offset + j] != 0U) return false;
                }
                break;
            case kRcs3DStateSampleMask:
                if (dwords[offset + 1U] != 1U) return false;
                break;
            case kRcs3DPrimitive:
                if (dwords[offset + 1U] != 0U || dwords[offset + 2U] != 3U ||
                    dwords[offset + 3U] != 0U || dwords[offset + 4U] != 1U ||
                    dwords[offset + 5U] != 0U || dwords[offset + 6U] != 0U) return false;
                break;
            default:
                break;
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
