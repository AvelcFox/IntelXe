#pragma once

#include <stdint.h>
#include <stddef.h>

namespace IntelXe {

constexpr size_t kEdidBlockSize = 128;

struct EdidDetailedTiming {
    uint32_t pixelClockKhz = 0;
    uint16_t hActive       = 0;
    uint16_t hBlank        = 0;
    uint16_t vActive       = 0;
    uint16_t vBlank        = 0;
    uint16_t hSyncOffset   = 0;
    uint16_t hSyncWidth    = 0;
    uint16_t vSyncOffset   = 0;
    uint16_t vSyncWidth    = 0;
    uint16_t widthMm       = 0;
    uint16_t heightMm      = 0;
    bool     interlaced    = false;
    bool     valid         = false;
};

struct EdidInfo {
    bool     headerValid       = false;
    bool     checksumValid     = false;
    bool     manufacturerValid = false;
    char     manufacturer[4]   = {};
    uint16_t productCode       = 0;
    uint32_t serialNumber      = 0;
    uint8_t  manufactureWeek   = 0;
    uint16_t manufactureYear   = 0;
    uint8_t  version           = 0;
    uint8_t  revision          = 0;
    uint8_t  extensionCount    = 0;
    EdidDetailedTiming preferredTiming {};
    bool     valid             = false;
};

// Hardware-independent EDID 1.3/1.4 base block parser.
class IntelXeEDID {
public:
    static bool verifyHeader(const uint8_t *block, size_t len);
    static bool verifyChecksum(const uint8_t *block, size_t len);
    static bool parseBaseBlock(const uint8_t *block, size_t len, EdidInfo &outInfo);
    static void logEdidInfo(const EdidInfo &info);
};

} // namespace IntelXe
