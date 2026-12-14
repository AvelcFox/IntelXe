#pragma once

#include <stdint.h>

namespace IntelXe {

constexpr uint32_t kBcsMiNoop             = 0x00000000U;
constexpr uint32_t kBcsMiBatchBufferEnd   = 0x05000000U;
constexpr uint32_t kBcsMaxBatchDwords     = 16384U; // 64 KB max BCS user batch

constexpr uint64_t kBcsMinAllowedPpgttVa  = 0x0000000001000000ULL;
constexpr uint64_t kBcsMaxAllowedPpgttVa  = 0x0000000100000000ULL;

constexpr uint32_t kBcsXyFastColorBlt     = (2U << 29) | (0x44U << 22) | 14U; // 16 DW
constexpr uint32_t kBcsXyFastCopyBlt      = (2U << 29) | (0x42U << 22) | 8U;  // 10 DW
constexpr uint32_t kBcsXyColorBlt         = 0x54300005U;                       // 7 DW (legacy)
constexpr uint32_t kBcsXySrcCopyBlt       = 0x54C00008U;                       // 10 DW (legacy)
constexpr uint32_t kBcsMiFlushDw          = 0x13000002U;                       // 4 DW (no post-sync write)

inline bool isValidBcsGpuVa(uint64_t va) {
    return (va >= kBcsMinAllowedPpgttVa) && (va < kBcsMaxAllowedPpgttVa);
}

inline bool validateBcsBatchCommands(const uint32_t *dwords, uint32_t dwordCount) {
    if (!dwords || dwordCount == 0U || dwordCount > kBcsMaxBatchDwords) {
        return false;
    }

    uint32_t offset = 0U;
    while (offset < dwordCount) {
        const uint32_t hdr = dwords[offset];
        uint32_t pktLen = 0U;

        if (hdr == kBcsMiNoop) {
            pktLen = 1U;
        } else if (hdr == kBcsMiFlushDw) {
            pktLen = 4U;
            if (pktLen > (dwordCount - offset)) {
                return false;
            }
            // Disallow post-sync writes to arbitrary addresses in user batches
            if (dwords[offset + 1U] != 0U || dwords[offset + 2U] != 0U ||
                dwords[offset + 3U] != 0U) {
                return false;
            }
        } else if (hdr == kBcsXyFastColorBlt) {
            pktLen = 16U;
            if (pktLen > (dwordCount - offset)) {
                return false;
            }
            const uint32_t pitch = dwords[offset + 1U] & 0xFFFFU;
            const uint16_t x1 = static_cast<uint16_t>(dwords[offset + 2U] & 0xFFFFU);
            const uint16_t y1 = static_cast<uint16_t>(dwords[offset + 2U] >> 16U);
            const uint16_t x2 = static_cast<uint16_t>(dwords[offset + 3U] & 0xFFFFU);
            const uint16_t y2 = static_cast<uint16_t>(dwords[offset + 3U] >> 16U);
            const uint64_t dstVa = static_cast<uint64_t>(dwords[offset + 4U]) |
                                   (static_cast<uint64_t>(dwords[offset + 5U]) << 32U);
            if (pitch == 0U || x2 <= x1 || y2 <= y1 || !isValidBcsGpuVa(dstVa)) {
                return false;
            }
        } else if (hdr == kBcsXyFastCopyBlt) {
            pktLen = 10U;
            if (pktLen > (dwordCount - offset)) {
                return false;
            }
            const uint32_t dstPitch = dwords[offset + 1U] & 0xFFFFU;
            const uint16_t dx1 = static_cast<uint16_t>(dwords[offset + 2U] & 0xFFFFU);
            const uint16_t dy1 = static_cast<uint16_t>(dwords[offset + 2U] >> 16U);
            const uint16_t dx2 = static_cast<uint16_t>(dwords[offset + 3U] & 0xFFFFU);
            const uint16_t dy2 = static_cast<uint16_t>(dwords[offset + 3U] >> 16U);
            const uint64_t dstVa = static_cast<uint64_t>(dwords[offset + 4U]) |
                                   (static_cast<uint64_t>(dwords[offset + 5U]) << 32U);
            const uint32_t srcPitch = dwords[offset + 7U] & 0xFFFFU;
            const uint64_t srcVa = static_cast<uint64_t>(dwords[offset + 8U]) |
                                   (static_cast<uint64_t>(dwords[offset + 9U]) << 32U);
            if (dstPitch == 0U || srcPitch == 0U || dx2 <= dx1 || dy2 <= dy1 ||
                !isValidBcsGpuVa(dstVa) || !isValidBcsGpuVa(srcVa)) {
                return false;
            }
        } else if (hdr == kBcsXyColorBlt) {
            pktLen = 7U;
            if (pktLen > (dwordCount - offset)) {
                return false;
            }
            const uint32_t pitch = dwords[offset + 1U] & 0xFFFFU;
            const uint64_t dstVa = static_cast<uint64_t>(dwords[offset + 4U]) |
                                   (static_cast<uint64_t>(dwords[offset + 5U]) << 32U);
            if (pitch == 0U || !isValidBcsGpuVa(dstVa)) {
                return false;
            }
        } else if ((hdr & 0xFFFC00FFU) == 0x54C00008U) { // XY_SRC_COPY_BLT (10 DW)
            pktLen = 10U;
            if (pktLen > (dwordCount - offset)) {
                return false;
            }
            const uint32_t dstPitch = dwords[offset + 1U] & 0xFFFFU;
            const uint64_t dstVa = static_cast<uint64_t>(dwords[offset + 4U]) |
                                   (static_cast<uint64_t>(dwords[offset + 5U]) << 32U);
            const uint32_t srcPitch = dwords[offset + 7U] & 0xFFFFU;
            const uint64_t srcVa = static_cast<uint64_t>(dwords[offset + 8U]) |
                                   (static_cast<uint64_t>(dwords[offset + 9U]) << 32U);
            if (dstPitch == 0U || srcPitch == 0U ||
                !isValidBcsGpuVa(dstVa) || !isValidBcsGpuVa(srcVa)) {
                return false;
            }
        } else {
            return false;
        }

        offset += pktLen;
    }

    return offset == dwordCount;
}

inline bool getBcsBatchPayloadDwordCount(const uint32_t *dwords,
                                         uint32_t dwordCount,
                                         uint32_t &outPayloadDwords) {
    outPayloadDwords = 0U;
    if (!dwords || dwordCount == 0U || dwordCount > kBcsMaxBatchDwords) {
        return false;
    }
    uint32_t payload = dwordCount;
    if (dwords[payload - 1U] == kBcsMiBatchBufferEnd) {
        --payload;
    } else if (payload >= 2U &&
               dwords[payload - 2U] == kBcsMiBatchBufferEnd &&
               dwords[payload - 1U] == kBcsMiNoop) {
        payload -= 2U;
    }
    if (payload == 0U) {
        return false;
    }
    outPayloadDwords = payload;
    return true;
}

} // namespace IntelXe
