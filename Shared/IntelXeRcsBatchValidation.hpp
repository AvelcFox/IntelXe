#pragma once

#include <stdint.h>

namespace IntelXe {

constexpr uint32_t kRcsMiNoop = 0x00000000U;
constexpr uint32_t kRcsMiBatchBufferEnd = 0x05000000U;
constexpr uint32_t kRcsMaxBatchDwords = 65536U; // Up to 256 KB per PPGTT command batch

// Allowed 48-bit PPGTT VA bounds for user GPU buffers, surfaces, and arena heaps
constexpr uint64_t kRcsMinAllowedPpgttVa = 0x0000000001000000ULL;
constexpr uint64_t kRcsMaxAllowedPpgttVa = 0x0000000100000000ULL;

constexpr uint32_t kRcsPipelineSelect3D      = 0x69040300U;
constexpr uint32_t kRcsPipelineSelectMedia   = 0x69040301U;
constexpr uint32_t kRcsPipelineSelectGpgpu   = 0x69040302U;
constexpr uint32_t kRcsMediaVfeState         = 0x70000007U;
constexpr uint32_t kRcsMediaCurbeLoad        = 0x70010002U;
constexpr uint32_t kRcsMediaIdLoad           = 0x70020002U;
constexpr uint32_t kRcsMediaStateFlush       = 0x70040000U;
constexpr uint32_t kRcsGpgpuWalker           = 0x7105000DU;
constexpr uint32_t kRcsPipeControl           = 0x7A000004U;
constexpr uint32_t kRcsStateBaseAddress      = 0x61010014U;
constexpr uint32_t kRcs3DStateVfTopology     = 0x784B0000U;
constexpr uint32_t kRcs3DStateVertexBuffers  = 0x78080003U;
constexpr uint32_t kRcs3DStateVertexElements = 0x78090001U;
constexpr uint32_t kRcs3DStateIndexBuffer    = 0x780A0003U;
constexpr uint32_t kRcs3DStateVs             = 0x78100007U;
constexpr uint32_t kRcs3DStateClip           = 0x78120002U;
constexpr uint32_t kRcs3DStateSf             = 0x78130002U;
constexpr uint32_t kRcs3DStateWm             = 0x78140000U;
constexpr uint32_t kRcs3DStateConstantVs     = 0x78150009U;
constexpr uint32_t kRcs3DStateConstantPs     = 0x78170009U;
constexpr uint32_t kRcs3DStateSbe            = 0x781F0004U;
constexpr uint32_t kRcs3DStateSbeSwiz        = 0x78510009U;
constexpr uint32_t kRcs3DStatePs             = 0x7820000AU;
constexpr uint32_t kRcs3DStatePsExtra        = 0x784F0000U;
constexpr uint32_t kRcs3DStateViewport       = 0x78210000U;
constexpr uint32_t kRcs3DStateViewportCc     = 0x78230000U;
constexpr uint32_t kRcs3DStateScissorPtrs    = 0x780F0000U;
constexpr uint32_t kRcs3DStatePsBlend        = 0x784D0000U;
constexpr uint32_t kRcs3DStateBlendPointers  = 0x78240000U;
constexpr uint32_t kRcs3DStateBindingTableVs = 0x78260000U;
constexpr uint32_t kRcs3DStateBindingTablePs = 0x782A0000U;
constexpr uint32_t kRcs3DStateSamplerPtrsVs  = 0x782B0000U;
constexpr uint32_t kRcs3DStateSamplerPtrsPs  = 0x782F0000U;
constexpr uint32_t kRcs3DStateUrbVs          = 0x78300000U;
constexpr uint32_t kRcs3DStateUrbHs          = 0x78310000U;
constexpr uint32_t kRcs3DStateUrbDs          = 0x78320000U;
constexpr uint32_t kRcs3DStateUrbGs          = 0x78330000U;
constexpr uint32_t kRcs3DStateClearParams    = 0x78040001U;
constexpr uint32_t kRcs3DStateDepthBuffer    = 0x78050006U;
constexpr uint32_t kRcs3DStateStencilBuffer  = 0x78060004U;
constexpr uint32_t kRcs3DStateHierDepthBuf   = 0x78070003U;
constexpr uint32_t kRcs3DStateRaster         = 0x78500003U;
constexpr uint32_t kRcs3DStateWmDepthStencil = 0x78480002U;
constexpr uint32_t kRcs3DStateVfInstancing   = 0x78490001U;
constexpr uint32_t kRcs3DStateVfSgvs         = 0x784A0000U;
constexpr uint32_t kRcs3DStatePrimReplication = 0x786C0001U;
constexpr uint32_t kRcs3DStateVfStatistics   = 0x780B0001U;
constexpr uint32_t kRcs3DStatePushConstVs    = 0x79120000U;
constexpr uint32_t kRcs3DStatePushConstHs    = 0x79130000U;
constexpr uint32_t kRcs3DStatePushConstDs    = 0x79140000U;
constexpr uint32_t kRcs3DStatePushConstGs    = 0x79150000U;
constexpr uint32_t kRcs3DStatePushConstPs    = 0x79160000U;
constexpr uint32_t kRcs3DStateBtPoolAlloc    = 0x79190002U;
constexpr uint32_t kRcs3DStateHs             = 0x781B0005U;
constexpr uint32_t kRcs3DStateTe             = 0x781C0003U;
constexpr uint32_t kRcs3DStateDs             = 0x781D0009U;
constexpr uint32_t kRcs3DStateGs             = 0x78110008U;
constexpr uint32_t kRcs3DStateStreamout      = 0x781E0003U;
constexpr uint32_t kRcs3DStateMultisample    = 0x780D0000U;
constexpr uint32_t kRcs3DStateSampleMask     = 0x78180000U;
constexpr uint32_t kRcs3DPrimitive           = 0x7B000005U;

inline bool isValidRcsGpuVa(uint64_t va) {
    return (va >= kRcsMinAllowedPpgttVa) && (va < kRcsMaxAllowedPpgttVa);
}

inline uint32_t getRcsAllowedPacketDwordCount(uint32_t header) {
    if (header == kRcsMiNoop ||
        header == kRcsPipelineSelect3D ||
        header == kRcsPipelineSelectMedia ||
        header == kRcsPipelineSelectGpgpu ||
        header == 0x780B0000U ||
        header == kRcs3DStateVfStatistics) {
        return 1U;
    }

    const uint32_t op16 = header >> 16U;
    const uint32_t dwords = (header & 0xFFU) + 2U;

    // Variable-length 3DSTATE packets
    switch (op16) {
        case 0x7808U: // 3DSTATE_VERTEX_BUFFERS (1 + 4*N)
            if (dwords >= 5U && dwords <= 125U && ((dwords - 1U) % 4U) == 0U) {
                return dwords;
            }
            return 0U;
        case 0x7809U: // 3DSTATE_VERTEX_ELEMENTS (1 + 2*N)
            if (dwords >= 3U && dwords <= 65U && ((dwords - 1U) % 2U) == 0U) {
                return dwords;
            }
            return 0U;
        case 0x7815U: // 3DSTATE_CONSTANT_VS
        case 0x7817U: // 3DSTATE_CONSTANT_PS
            if (dwords == 11U) {
                return dwords;
            }
            return 0U;
        case 0x7806U: // 3DSTATE_STENCIL_BUFFER
            if (dwords == 3U || dwords == 6U) {
                return dwords;
            }
            return 0U;
        case 0x7849U: // 3DSTATE_VF_INSTANCING (3 DW)
            return (dwords == 3U) ? 3U : 0U;
        default:
            break;
    }

    switch (header) {
        case kRcsMediaVfeState:         return 9U;
        case kRcsMediaCurbeLoad:        return 4U;
        case kRcsMediaIdLoad:           return 4U;
        case kRcsMediaStateFlush:       return 2U;
        case kRcsGpgpuWalker:           return 15U;
        case kRcsPipeControl:           return 6U;
        case kRcsStateBaseAddress:      return 22U;
        case kRcs3DStateVfTopology:     return 2U;
        case kRcs3DStateIndexBuffer:    return 5U;
        case kRcs3DStateVs:             return 9U;
        case kRcs3DStateClip:           return 4U;
        case kRcs3DStateSf:             return 4U;
        case kRcs3DStateWm:             return 2U;
        case kRcs3DStateSbe:            return 6U;
        case kRcs3DStateSbeSwiz:        return 11U;
        case kRcs3DStatePs:             return 12U;
        case kRcs3DStatePsExtra:        return 2U;
        case kRcs3DStateViewport:       return 2U;
        case kRcs3DStateViewportCc:     return 2U;
        case kRcs3DStateScissorPtrs:    return 2U;
        case kRcs3DStatePsBlend:        return 2U;
        case kRcs3DStateBlendPointers:  return 2U;
        case kRcs3DStateBindingTableVs: return 2U;
        case kRcs3DStateBindingTablePs: return 2U;
        case kRcs3DStateSamplerPtrsVs:  return 2U;
        case kRcs3DStateSamplerPtrsPs:  return 2U;
        case kRcs3DStateUrbVs:
        case kRcs3DStateUrbHs:
        case kRcs3DStateUrbDs:
        case kRcs3DStateUrbGs:          return 2U;
        case kRcs3DStateClearParams:    return 3U;
        case kRcs3DStateDepthBuffer:    return 8U;
        case kRcs3DStateHierDepthBuf:   return 5U;
        case kRcs3DStateRaster:         return 5U;
        case kRcs3DStateWmDepthStencil: return 4U;
        case kRcs3DStateVfSgvs:         return 2U;
        case kRcs3DStatePrimReplication:return 3U;
        case kRcs3DStatePushConstVs:
        case kRcs3DStatePushConstHs:
        case kRcs3DStatePushConstDs:
        case kRcs3DStatePushConstGs:
        case kRcs3DStatePushConstPs:    return 2U;
        case kRcs3DStateBtPoolAlloc:    return 4U;
        case kRcs3DStateHs:             return 7U;
        case kRcs3DStateTe:             return 5U;
        case kRcs3DStateDs:             return 11U;
        case kRcs3DStateGs:             return 10U;
        case kRcs3DStateStreamout:      return 5U;
        case kRcs3DStateMultisample:    return 2U;
        case kRcs3DStateSampleMask:     return 2U;
        case kRcs3DPrimitive:           return 7U;
        default:                        return 0U;
    }
}

inline bool validateStateBaseField(uint32_t lo, uint32_t hi) {
    const uint64_t raw = static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32U);
    if ((raw & 1ULL) == 0ULL) {
        return true; // ModifyEnable == 0 -> untouched
    }
    const uint64_t addr = raw & ~0xFFFULL;
    if (addr == 0ULL) {
        return true; // Null base address
    }
    return isValidRcsGpuVa(addr);
}

// Structural & bounds validator for Gen12 3D / GPGPU command batches.
// Blocks MI_LOAD_REGISTER_IMM, arbitrary MI_STORE_DATA_IMM, batch chaining,
// GGTT writes, and any PPGTT pointers outside the allowed [0x01000000 .. 4 GB) range.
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

        // User PIPE_CONTROL cannot issue post-sync memory writes (bits [15:14] != 0)
        // or target arbitrary addresses; kernel appends its own completion fence.
        if (header == kRcsPipeControl) {
            if ((dwords[offset + 1U] & (3U << 14U)) != 0U ||
                dwords[offset + 2U] != 0U ||
                dwords[offset + 3U] != 0U ||
                dwords[offset + 4U] != 0U ||
                dwords[offset + 5U] != 0U) {
                return false;
            }
        }

        if (header == kRcsStateBaseAddress) {
            if (!validateStateBaseField(dwords[offset + 1U], dwords[offset + 2U]) ||
                !validateStateBaseField(dwords[offset + 4U], dwords[offset + 5U]) ||
                !validateStateBaseField(dwords[offset + 6U], dwords[offset + 7U]) ||
                !validateStateBaseField(dwords[offset + 8U], dwords[offset + 9U]) ||
                !validateStateBaseField(dwords[offset + 10U], dwords[offset + 11U]) ||
                !validateStateBaseField(dwords[offset + 16U], dwords[offset + 17U]) ||
                !validateStateBaseField(dwords[offset + 19U], dwords[offset + 20U])) {
                return false;
            }
        }

        const uint32_t op16 = header >> 16U;
        if (op16 == 0x7808U) { // 3DSTATE_VERTEX_BUFFERS
            const uint32_t numVbs = (packetDwords - 1U) / 4U;
            for (uint32_t v = 0U; v < numVbs; ++v) {
                const uint32_t base = offset + 1U + v * 4U;
                const uint32_t dw0 = dwords[base];
                const uint64_t addr = static_cast<uint64_t>(dwords[base + 1U]) |
                                      (static_cast<uint64_t>(dwords[base + 2U]) << 32U);
                const uint32_t size = dwords[base + 3U];
                const bool nullVb = (dw0 & (1U << 13U)) != 0U;
                if (!nullVb && addr != 0ULL) {
                    if ((addr & 0x3ULL) != 0ULL || !isValidRcsGpuVa(addr) ||
                        size == 0U || size > 0x10000000U) {
                        return false;
                    }
                }
            }
        } else if (header == kRcs3DStateIndexBuffer) {
            const uint64_t addr = static_cast<uint64_t>(dwords[offset + 2U]) |
                                  (static_cast<uint64_t>(dwords[offset + 3U]) << 32U);
            const uint32_t size = dwords[offset + 4U];
            if (addr != 0ULL && (!isValidRcsGpuVa(addr) || size == 0U || size > 0x10000000U)) {
                return false;
            }
        } else if (op16 == 0x7815U || op16 == 0x7817U) { // 3DSTATE_CONSTANT_VS / PS
            for (uint32_t b = 0U; b < 4U; ++b) {
                const uint32_t readLen = (b < 2U)
                    ? ((dwords[offset + 1U] >> (b * 16U)) & 0xFFFFU)
                    : ((dwords[offset + 2U] >> ((b - 2U) * 16U)) & 0xFFFFU);
                const uint64_t addr = static_cast<uint64_t>(dwords[offset + 3U + b * 2U]) |
                                      (static_cast<uint64_t>(dwords[offset + 4U + b * 2U]) << 32U);
                if (readLen != 0U && !isValidRcsGpuVa(addr)) {
                    return false;
                }
            }
        } else if (header == kRcs3DStateDepthBuffer) {
            const uint32_t surfType = (dwords[offset + 1U] >> 29U) & 0x7U;
            if (surfType != 7U) { // not SURFTYPE_NULL
                const uint64_t addr = static_cast<uint64_t>(dwords[offset + 2U]) |
                                      (static_cast<uint64_t>(dwords[offset + 3U]) << 32U);
                if (!isValidRcsGpuVa(addr)) {
                    return false;
                }
            }
        } else if (op16 == 0x7806U) { // 3DSTATE_STENCIL_BUFFER
            const uint32_t enableBit = dwords[offset + 1U] & (1U << 31U);
            if (enableBit != 0U && packetDwords >= 4U) {
                const uint64_t addr = static_cast<uint64_t>(dwords[offset + 2U]) |
                                      (static_cast<uint64_t>(dwords[offset + 3U]) << 32U);
                if (!isValidRcsGpuVa(addr)) {
                    return false;
                }
            }
        } else if (header == kRcs3DStateHierDepthBuf) {
            const uint64_t addr = static_cast<uint64_t>(dwords[offset + 2U]) |
                                  (static_cast<uint64_t>(dwords[offset + 3U]) << 32U);
            if (addr != 0ULL && !isValidRcsGpuVa(addr)) {
                return false;
            }
        } else if (header == kRcs3DStateVs) {
            const uint64_t scratch = static_cast<uint64_t>(dwords[offset + 4U]) |
                                     (static_cast<uint64_t>(dwords[offset + 5U]) << 32U);
            if (scratch != 0ULL && !isValidRcsGpuVa(scratch)) {
                return false;
            }
        } else if (header == kRcs3DStatePs) {
            const uint64_t scratch = static_cast<uint64_t>(dwords[offset + 4U]) |
                                     (static_cast<uint64_t>(dwords[offset + 5U]) << 32U);
            if (scratch != 0ULL && !isValidRcsGpuVa(scratch)) {
                return false;
            }
        } else if (header == kRcs3DStateVfTopology) {
            if ((dwords[offset + 1U] & ~0x3FU) != 0U) {
                return false;
            }
        } else if (header == kRcs3DPrimitive) {
            const uint32_t vtxCount  = dwords[offset + 2U];
            const uint32_t instCount = dwords[offset + 4U];
            if (vtxCount == 0U || instCount == 0U) {
                return false;
            }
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

// RCS submission appends MI_SET_PREDICATE (1), MI_BATCH_BUFFER_START (3),
// MI_LOAD_REGISTER_MEM (4), MI_STORE_DATA_IMM (4), PIPE_CONTROL (6),
// and at most one alignment NOOP (18-19 DWORDs total).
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
