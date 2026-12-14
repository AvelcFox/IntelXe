#pragma once

#include <stdint.h>
#include "../Shared/IntelXeTypes.hpp"

namespace IntelXe {

class IntelXeMMIO;

enum class DiagStatus : uint8_t {
    Unavailable = 0,
    Valid,
    Pending,
    Suspicious,
    Inconsistent
};

struct PowerWellDomainState {
    uint32_t   rawBiosReg    = 0;
    uint32_t   rawDriverReg  = 0;
    bool       biosRequest   = false;
    bool       biosState     = false;
    bool       driverRequest = false;
    bool       driverState   = false;
    bool       anyActive     = false;
    DiagStatus status        = DiagStatus::Unavailable;
};

class IntelXePowerWell {
public:
    // Pure decoder for index-0 power well (AUX_A or DDI_A)
    static PowerWellDomainState decodeIdx0(bool biosOk, uint32_t biosVal,
                                           bool driverOk, uint32_t driverVal);

#ifdef KERNEL
    // Read-only hardware queries via IntelXeMMIO (bounded 2-sample check for Pending)
    static PowerWellDomainState readAuxA(const IntelXeMMIO &mmio);
    static PowerWellDomainState readDdiA(const IntelXeMMIO &mmio);
    static bool requestAuxAndDdiPowerWells(IntelXeMMIO &mmio);
#endif
};

} // namespace IntelXe
