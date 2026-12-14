#include "IntelXePowerWell.hpp"
#include "IntelXeRegisters.hpp"
#ifdef KERNEL
#include "IntelXeMMIO.hpp"
#include <IOKit/IOLib.h>
#endif

namespace IntelXe {

PowerWellDomainState IntelXePowerWell::decodeIdx0(bool biosOk, uint32_t biosVal,
                                                  bool driverOk, uint32_t driverVal) {
    PowerWellDomainState out {};
    if (!biosOk || !driverOk) {
        out.status = DiagStatus::Unavailable;
        return out;
    }

    out.rawBiosReg    = biosVal;
    out.rawDriverReg  = driverVal;
    out.biosRequest   = (biosVal & Regs::kPwrWellIdx0Req) != 0U;
    out.biosState     = (biosVal & Regs::kPwrWellIdx0State) != 0U;
    out.driverRequest = (driverVal & Regs::kPwrWellIdx0Req) != 0U;
    out.driverState   = (driverVal & Regs::kPwrWellIdx0State) != 0U;
    out.anyActive     = out.biosState || out.driverState;

    // Request=1 with State=0 in a single snapshot is a transitional Pending state, not an error.
    if ((out.biosRequest && !out.biosState) || (out.driverRequest && !out.driverState)) {
        out.status = DiagStatus::Pending;
    } else if ((!out.biosRequest && !out.driverRequest) && out.anyActive) {
        out.status = DiagStatus::Suspicious;
    } else {
        out.status = DiagStatus::Valid;
    }

    return out;
}

#ifdef KERNEL
PowerWellDomainState IntelXePowerWell::readAuxA(const IntelXeMMIO &mmio) {
    uint32_t biosVal = 0;
    uint32_t drvVal  = 0;
    bool biosOk = mmio.read32(Regs::kIclPwrWellCtlAux1, biosVal);
    bool drvOk  = mmio.read32(Regs::kIclPwrWellCtlAux2, drvVal);
    auto st = decodeIdx0(biosOk, biosVal, drvOk, drvVal);
    if (st.status == DiagStatus::Pending) {
        // Bounded second read-only sample without timers or mutations
        biosOk = mmio.read32(Regs::kIclPwrWellCtlAux1, biosVal);
        drvOk  = mmio.read32(Regs::kIclPwrWellCtlAux2, drvVal);
        st = decodeIdx0(biosOk, biosVal, drvOk, drvVal);
    }
    return st;
}

PowerWellDomainState IntelXePowerWell::readDdiA(const IntelXeMMIO &mmio) {
    uint32_t biosVal = 0;
    uint32_t drvVal  = 0;
    bool biosOk = mmio.read32(Regs::kIclPwrWellCtlDdi1, biosVal);
    bool drvOk  = mmio.read32(Regs::kIclPwrWellCtlDdi2, drvVal);
    auto st = decodeIdx0(biosOk, biosVal, drvOk, drvVal);
    if (st.status == DiagStatus::Pending) {
        biosOk = mmio.read32(Regs::kIclPwrWellCtlDdi1, biosVal);
        drvOk  = mmio.read32(Regs::kIclPwrWellCtlDdi2, drvVal);
        st = decodeIdx0(biosOk, biosVal, drvOk, drvVal);
    }
    return st;
}

bool IntelXePowerWell::requestAuxAndDdiPowerWells(IntelXeMMIO &mmio) {
    if (!mmio.isWritable()) {
        return false;
    }
    auto ensureIdx0 = [&mmio](uint32_t biosReg, uint32_t drvReg) -> bool {
        uint32_t biosVal = 0;
        uint32_t drvVal  = 0;
        if (!mmio.read32(biosReg, biosVal) || !mmio.read32(drvReg, drvVal)) {
            return false;
        }
        if (((biosVal | drvVal) & Regs::kPwrWellIdx0State) != 0U) {
            return true;
        }
        if ((drvVal & Regs::kPwrWellIdx0Req) == 0U) {
            if (!mmio.write32(drvReg, drvVal | Regs::kPwrWellIdx0Req)) {
                return false;
            }
        }
        for (uint32_t i = 0; i < 100U; ++i) {
            if (!mmio.read32(drvReg, drvVal)) {
                return false;
            }
            if ((drvVal & Regs::kPwrWellIdx0State) != 0U) {
                return true;
            }
            IODelay(100);
        }
        return false;
    };

    const bool auxOk = ensureIdx0(Regs::kIclPwrWellCtlAux1, Regs::kIclPwrWellCtlAux2);
    const bool ddiOk = ensureIdx0(Regs::kIclPwrWellCtlDdi1, Regs::kIclPwrWellCtlDdi2);
    return auxOk && ddiOk;
}
#endif

} // namespace IntelXe
