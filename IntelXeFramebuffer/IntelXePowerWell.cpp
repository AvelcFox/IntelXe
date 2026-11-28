#include "IntelXePowerWell.hpp"
#include "IntelXeRegisters.hpp"
#ifdef KERNEL
#include "IntelXeMMIO.hpp"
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
#endif

} // namespace IntelXe
