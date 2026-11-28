#include "../IntelXeFramebuffer/IntelXePowerWell.hpp"
#include "../IntelXeFramebuffer/IntelXePPS.hpp"
#include "../IntelXeFramebuffer/IntelXeDisplayDiagnostics.hpp"
#include "../IntelXeFramebuffer/IntelXeRegisters.hpp"
#include <cassert>
#include <cstdio>

using namespace IntelXe;

int main() {
    // --- Power Well Tests ---
    {
        auto pw00 = IntelXePowerWell::decodeIdx0(true, 0x0, true, 0x0);
        assert(pw00.status == DiagStatus::Valid && !pw00.anyActive);

        auto pw10 = IntelXePowerWell::decodeIdx0(true, 0x0, true, Regs::kPwrWellIdx0Req);
        assert(pw10.status == DiagStatus::Pending);

        auto pw11 = IntelXePowerWell::decodeIdx0(true, 0x3, true, 0x0);
        assert(pw11.status == DiagStatus::Valid && pw11.anyActive);

        auto pw01 = IntelXePowerWell::decodeIdx0(true, Regs::kPwrWellIdx0State, true, 0x0);
        assert(pw01.status == DiagStatus::Suspicious);

        auto pwUn = IntelXePowerWell::decodeIdx0(false, 0x0, true, 0x3);
        assert(pwUn.status == DiagStatus::Unavailable);
        std::printf("[PASS] PowerWell: 0/0, 1/0(Pending), 1/1, 0/1(Suspicious), Unavailable\n");
    }

    // --- PPS Tests ---
    {
        auto ppsOff = IntelXePPS::decode(true, 0x0, true, 0x0);
        assert(ppsOff.panelStatus == DiagStatus::Valid && ppsOff.seqState == PpsSeqState::OffIdle);

        auto ppsOn = IntelXePPS::decode(true, Regs::kPpOn | Regs::kPpReady | 0x8U, true, Regs::kPpPanelPowerOn);
        assert(ppsOn.panelStatus == DiagStatus::Valid && ppsOn.seqState == PpsSeqState::OnIdle);
        assert(ppsOn.vddRequestedOrPanelOn && !ppsOn.ctrlForceVdd);

        auto ppsUp = IntelXePPS::decode(true, Regs::kPpOn | (1U << Regs::kPpSequenceShift) | 0x9U, true, 0x0);
        assert(ppsUp.panelStatus == DiagStatus::Pending && ppsUp.sequence == PpsSequence::PowerUp);
        assert(ppsUp.seqState == PpsSeqState::OnS1_0);

        auto ppsRes = IntelXePPS::decode(true, Regs::kPpOn | Regs::kPpReady | 0x5U, true, 0x0);
        assert(ppsRes.seqState == PpsSeqState::UnknownReserved && ppsRes.panelStatus == DiagStatus::Suspicious);

        auto ppsForce = IntelXePPS::decode(true, 0x0, true, Regs::kEdpForceVdd);
        assert(ppsForce.ctrlForceVdd && !ppsForce.panelPowerOn && ppsForce.vddRequestedOrPanelOn);

        auto ppsPartial = IntelXePPS::decode(false, 0, true, Regs::kEdpForceVdd);
        assert(ppsPartial.panelStatus == DiagStatus::Unavailable && ppsPartial.vddHeuristicStatus == DiagStatus::Suspicious);
        std::printf("[PASS] PPS: ON/READY, PP_SEQUENCE, PP_SEQUENCE_STATE, Reserved, ForceVDD, Control/Actual separation\n");
    }

    // --- CDCLK Tests ---
    {
        auto cUnavail = IntelXeDisplayDiagnostics::decodeCdclk(false, 0);
        assert(cUnavail.status == DiagStatus::Unavailable);

        auto cZero = IntelXeDisplayDiagnostics::decodeCdclk(true, 0);
        assert(cZero.status == DiagStatus::Suspicious && cZero.freqKhz == 0);

        // 324 MHz (decimal=647), div=/2 (2<<22), mdclkPll=1 (1<<19)
        auto c324 = IntelXeDisplayDiagnostics::decodeCdclk(true, 647U | (2U << 22) | (1U << 19));
        assert(c324.status == DiagStatus::Valid && c324.freqKhz == 324000);
        assert(c324.cd2xDivSel == 2 && c324.mdclkSourcePll);

        // 652.8 MHz (decimal=1304), div=/1 (0<<22)
        auto c652 = IntelXeDisplayDiagnostics::decodeCdclk(true, 1304U);
        assert(c652.status == DiagStatus::Valid && c652.freqKhz == 652800 && c652.cd2xDivSel == 0);

        // Unknown decimal (e.g. 999) -> Suspicious, freqKhz=0
        auto cUnk = IntelXeDisplayDiagnostics::decodeCdclk(true, 999U);
        assert(cUnk.status == DiagStatus::Suspicious && cUnk.freqKhz == 0);
        std::printf("[PASS] CDCLK: Unavailable, Zero, 324MHz/div2, 652.8MHz/div1, Unknown(Suspicious)\n");
    }

    std::printf("All Stage 2.4.1.1 PowerWell, PPS & CDCLK tests passed.\n");
    return 0;
}
