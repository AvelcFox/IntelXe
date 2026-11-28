#include "IntelXeEDID.hpp"

#ifdef KERNEL
#include <IOKit/IOLib.h>
#define XE_EDID_LOG(fmt, ...) IOLog("IntelXeEDID: " fmt "\n", ##__VA_ARGS__)
#else
#include <cstdio>
#define XE_EDID_LOG(fmt, ...) std::printf("IntelXeEDID: " fmt "\n", ##__VA_ARGS__)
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

    // Manufacturer ID (bytes 8..9, big-endian 5-bit compressed ASCII: 1='A'..26='Z')
    const uint16_t mfgRaw = (static_cast<uint16_t>(block[8]) << 8) | block[9];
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

    outInfo.productCode = static_cast<uint16_t>(block[10]) |
                          (static_cast<uint16_t>(block[11]) << 8);
    outInfo.serialNumber = static_cast<uint32_t>(block[12])        |
                           (static_cast<uint32_t>(block[13]) << 8) |
                           (static_cast<uint32_t>(block[14]) << 16)|
                           (static_cast<uint32_t>(block[15]) << 24);
    outInfo.manufactureWeek = block[16];
    outInfo.manufactureYear = static_cast<uint16_t>(block[17]) + 1990U;
    outInfo.version         = block[18];
    outInfo.revision        = block[19];
    outInfo.extensionCount  = block[126];

    // Detailed Timing Descriptor #0 at offset 0x36 (54)
    const uint8_t *dtd = block + 0x36;
    const uint16_t pixelClk10Khz = static_cast<uint16_t>(dtd[0]) |
                                   (static_cast<uint16_t>(dtd[1]) << 8);
    if (pixelClk10Khz != 0) {
        EdidDetailedTiming &t = outInfo.preferredTiming;
        t.pixelClockKhz = static_cast<uint32_t>(pixelClk10Khz) * 10U;
        t.hActive       = static_cast<uint16_t>(dtd[2]) |
                          (static_cast<uint16_t>((dtd[4] >> 4) & 0x0FU) << 8);
        t.hBlank        = static_cast<uint16_t>(dtd[3]) |
                          (static_cast<uint16_t>(dtd[4] & 0x0FU) << 8);
        t.vActive       = static_cast<uint16_t>(dtd[5]) |
                          (static_cast<uint16_t>((dtd[7] >> 4) & 0x0FU) << 8);
        t.vBlank        = static_cast<uint16_t>(dtd[6]) |
                          (static_cast<uint16_t>(dtd[7] & 0x0FU) << 8);
        t.hSyncOffset   = static_cast<uint16_t>(dtd[8]) |
                          (static_cast<uint16_t>((dtd[11] >> 6) & 0x03U) << 8);
        t.hSyncWidth    = static_cast<uint16_t>(dtd[9]) |
                          (static_cast<uint16_t>((dtd[11] >> 4) & 0x03U) << 8);
        t.vSyncOffset   = static_cast<uint16_t>((dtd[10] >> 4) & 0x0FU) |
                          (static_cast<uint16_t>((dtd[11] >> 2) & 0x03U) << 4);
        t.vSyncWidth    = static_cast<uint16_t>(dtd[10] & 0x0FU) |
                          (static_cast<uint16_t>(dtd[11] & 0x03U) << 4);
        t.widthMm       = static_cast<uint16_t>(dtd[12]) |
                          (static_cast<uint16_t>((dtd[14] >> 4) & 0x0FU) << 8);
        t.heightMm      = static_cast<uint16_t>(dtd[13]) |
                          (static_cast<uint16_t>(dtd[14] & 0x0FU) << 8);
        t.interlaced    = (dtd[17] & 0x80U) != 0;
        t.valid         = (t.pixelClockKhz > 0 &&
                           t.hActive > 0 && t.vActive > 0 &&
                           t.hBlank > 0 && t.vBlank > 0);
    }

    outInfo.valid = true;
    return true;
}

void IntelXeEDID::logEdidInfo(const EdidInfo &info) {
    if (!info.valid) {
        XE_EDID_LOG("Invalid EDID (header=%d checksum=%d)",
                    info.headerValid ? 1 : 0, info.checksumValid ? 1 : 0);
        return;
    }
    XE_EDID_LOG("EDID v%u.%u: Mfg=%s Prod=0x%04x Week=%u/%u Ext=%u",
                info.version, info.revision, info.manufacturer,
                info.productCode, info.manufactureWeek, info.manufactureYear,
                info.extensionCount);
    if (info.preferredTiming.valid) {
        const auto &t = info.preferredTiming;
        XE_EDID_LOG("  Preferred DTD: %ux%u (blank %ux%u) pclk=%u kHz (%ux%u mm, interlaced=%d)",
                    t.hActive, t.vActive, t.hBlank, t.vBlank,
                    t.pixelClockKhz, t.widthMm, t.heightMm, t.interlaced ? 1 : 0);
    }
}

} // namespace IntelXe
