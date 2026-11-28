#include "IntelXeEDID.hpp"

#ifdef KERNEL
#include <IOKit/IOLib.h>
#define XE_EDID_LOG(fmt, ...) IOLog("[IntelXe] EDID: " fmt "\n", ##__VA_ARGS__)
#else
#include <cstdio>
#define XE_EDID_LOG(fmt, ...) std::printf("[IntelXe] EDID: " fmt "\n", ##__VA_ARGS__)
#endif

namespace IntelXe {

bool IntelXeEDID::verifyHeader(const uint8_t *block, size_t len) {
    if (!block || len < kEdidBlockSize) {
        return false;
    }
    static constexpr uint8_t kExpectedHeader[8] = {
        0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00
    };
    for (size_t i = 0; i < 8; ++i) {
        if (block[i] != kExpectedHeader[i]) {
            return false;
        }
    }
    return true;
}

bool IntelXeEDID::verifyChecksum(const uint8_t *block, size_t len) {
    if (!block || len < kEdidBlockSize) {
        return false;
    }
    uint32_t sum = 0;
    for (size_t i = 0; i < kEdidBlockSize; ++i) {
        sum += block[i];
    }
    return (sum & 0xFFU) == 0U;
}

bool IntelXeEDID::parseDetailedTiming(const uint8_t *dtd, EdidDetailedTiming &outTiming) {
    outTiming = {};
    if (!dtd) {
        return false;
    }

    const uint16_t pixelClk10Khz = static_cast<uint16_t>(
        static_cast<uint32_t>(dtd[0]) | (static_cast<uint32_t>(dtd[1]) << 8));
    if (pixelClk10Khz == 0) {
        return false;
    }

    outTiming.pixelClockKhz = static_cast<uint32_t>(pixelClk10Khz) * 10U;
    outTiming.hActive       = static_cast<uint16_t>(dtd[2] | (((dtd[4] >> 4) & 0x0FU) << 8));
    outTiming.hBlank        = static_cast<uint16_t>(dtd[3] | ((dtd[4] & 0x0FU) << 8));
    outTiming.vActive       = static_cast<uint16_t>(dtd[5] | (((dtd[7] >> 4) & 0x0FU) << 8));
    outTiming.vBlank        = static_cast<uint16_t>(dtd[6] | ((dtd[7] & 0x0FU) << 8));
    outTiming.hSyncOffset   = static_cast<uint16_t>(dtd[8] | (((dtd[11] >> 6) & 0x03U) << 8));
    outTiming.hSyncWidth    = static_cast<uint16_t>(dtd[9] | (((dtd[11] >> 4) & 0x03U) << 8));
    outTiming.vSyncOffset   = static_cast<uint16_t>(((dtd[10] >> 4) & 0x0FU) | (((dtd[11] >> 2) & 0x03U) << 4));
    outTiming.vSyncWidth    = static_cast<uint16_t>((dtd[10] & 0x0FU) | ((dtd[11] & 0x03U) << 4));
    outTiming.widthMm       = static_cast<uint16_t>(dtd[12] | (((dtd[14] >> 4) & 0x0FU) << 8));
    outTiming.heightMm      = static_cast<uint16_t>(dtd[13] | ((dtd[14] & 0x0FU) << 8));
    outTiming.interlaced    = (dtd[17] & 0x80U) != 0;

    outTiming.valid = (outTiming.pixelClockKhz > 0 &&
                       outTiming.hActive > 0 && outTiming.vActive > 0 &&
                       outTiming.hBlank > 0 && outTiming.vBlank > 0);
    return outTiming.valid;
}

bool IntelXeEDID::parseBaseBlock(const uint8_t *block, size_t len, EdidInfo &outInfo) {
    outInfo = {};
    if (!block || len < kEdidBlockSize) {
        return false;
    }

    outInfo.headerValid   = verifyHeader(block, len);
    outInfo.checksumValid = verifyChecksum(block, len);
    if (!outInfo.headerValid || !outInfo.checksumValid) {
        return false;
    }

    const uint16_t mfgRaw = static_cast<uint16_t>(
        (static_cast<uint32_t>(block[8]) << 8) | static_cast<uint32_t>(block[9]));
    const uint8_t c0 = static_cast<uint8_t>((mfgRaw >> 10) & 0x1FU);
    const uint8_t c1 = static_cast<uint8_t>((mfgRaw >> 5)  & 0x1FU);
    const uint8_t c2 = static_cast<uint8_t>(mfgRaw         & 0x1FU);
    if (c0 >= 1 && c0 <= 26 && c1 >= 1 && c1 <= 26 && c2 >= 1 && c2 <= 26) {
        outInfo.manufacturer[0] = static_cast<char>(c0 + '@');
        outInfo.manufacturer[1] = static_cast<char>(c1 + '@');
        outInfo.manufacturer[2] = static_cast<char>(c2 + '@');
        outInfo.manufacturer[3] = '\0';
        outInfo.manufacturerValid = true;
    } else {
        outInfo.manufacturer[0] = '?';
        outInfo.manufacturer[1] = '?';
        outInfo.manufacturer[2] = '?';
        outInfo.manufacturer[3] = '\0';
        outInfo.manufacturerValid = false;
    }

    outInfo.productCode = static_cast<uint16_t>(
        static_cast<uint32_t>(block[10]) | (static_cast<uint32_t>(block[11]) << 8));
    outInfo.serialNumber = static_cast<uint32_t>(block[12])         |
                           (static_cast<uint32_t>(block[13]) << 8)  |
                           (static_cast<uint32_t>(block[14]) << 16) |
                           (static_cast<uint32_t>(block[15]) << 24);
    outInfo.manufactureWeek = block[16];
    outInfo.manufactureYear = static_cast<uint16_t>(block[17]) + 1990U;
    outInfo.version         = block[18];
    outInfo.revision        = block[19];
    outInfo.extensionCount  = block[126];

    // Parse all 4 DTD slots in base block (0x36, 0x48, 0x5A, 0x6C)
    for (size_t slot = 0; slot < 4; ++slot) {
        EdidDetailedTiming t {};
        if (parseDetailedTiming(block + 0x36 + (slot * 18U), t)) {
            if (slot == 0) {
                outInfo.preferredTiming = t;
            }
            if (outInfo.timingCount < kEdidMaxTimings) {
                outInfo.timings[outInfo.timingCount++] = t;
            }
        }
    }

    outInfo.valid = true;
    return true;
}

bool IntelXeEDID::parseFull(const uint8_t *edidData, size_t totalLen, EdidInfo &outInfo) {
    if (!parseBaseBlock(edidData, totalLen, outInfo)) {
        return false;
    }

    const size_t availableExt = (totalLen / kEdidBlockSize) - 1U;
    const size_t extToParse   = (outInfo.extensionCount < availableExt)
                                ? outInfo.extensionCount
                                : availableExt;

    for (size_t i = 0; i < extToParse; ++i) {
        const uint8_t *ext = edidData + ((i + 1U) * kEdidBlockSize);
        if (!verifyChecksum(ext, kEdidBlockSize)) {
            continue;
        }
        outInfo.validExtBlocks++;

        // CEA-861 extension (tag 0x02): DTDs start at byte 2 (dtdOffset), >= 4
        if (ext[0] == 0x02U) {
            const uint8_t dtdOffset = ext[2];
            if (dtdOffset >= 4U && dtdOffset <= 127U - 18U) {
                for (size_t off = dtdOffset; off + 18U <= 127U; off += 18U) {
                    EdidDetailedTiming t {};
                    if (parseDetailedTiming(ext + off, t) && outInfo.timingCount < kEdidMaxTimings) {
                        outInfo.timings[outInfo.timingCount++] = t;
                    }
                }
            }
        }
    }

    return true;
}

uint32_t IntelXeEDID::computeRefreshHz16_16(const EdidDetailedTiming &t) {
    if (!t.valid) {
        return 0;
    }
    const uint64_t hTotal = static_cast<uint64_t>(t.hActive) + t.hBlank;
    const uint64_t vTotal = static_cast<uint64_t>(t.vActive) + t.vBlank;
    const uint64_t denom  = hTotal * vTotal;
    if (denom == 0) {
        return 0;
    }
    const uint64_t pclkHz = static_cast<uint64_t>(t.pixelClockKhz) * 1000ULL;
    return static_cast<uint32_t>((pclkHz << 16) / denom);
}

void IntelXeEDID::logEdidInfo(const EdidInfo &info) {
    if (!info.valid) {
        XE_EDID_LOG("Invalid EDID (header=%d checksum=%d)",
                    info.headerValid ? 1 : 0, info.checksumValid ? 1 : 0);
        return;
    }
    XE_EDID_LOG("EDID v%u.%u: Mfg=%s Prod=0x%04x Week=%u/%u Ext=%u (valid=%u) Timings=%zu",
                info.version, info.revision, info.manufacturer,
                info.productCode, info.manufactureWeek, info.manufactureYear,
                info.extensionCount, info.validExtBlocks, info.timingCount);
    if (info.preferredTiming.valid) {
        const auto &t = info.preferredTiming;
        XE_EDID_LOG("  Preferred DTD: %ux%u (blank %ux%u) pclk=%u kHz (%ux%u mm, interlaced=%d)",
                    t.hActive, t.vActive, t.hBlank, t.vBlank,
                    t.pixelClockKhz, t.widthMm, t.heightMm, t.interlaced ? 1 : 0);
    }
}

} // namespace IntelXe
