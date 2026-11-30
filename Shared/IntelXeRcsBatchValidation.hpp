#pragma once

#include <stdint.h>

namespace IntelXe {

constexpr uint32_t kRcsMiNoop = 0x00000000U;
constexpr uint32_t kRcsMiBatchBufferEnd = 0x05000000U;
constexpr uint32_t kRcsMaxBatchDwords = 1024U;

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
