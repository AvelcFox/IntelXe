#pragma once

#include <stdint.h>
#include "IntelXeDisplayTopology.hpp"
#include "IntelXeDPCD.hpp"
#include "IntelXeMMIO.hpp"

namespace IntelXe {

// Tiger Lake-U Combo PHY MMIO register offsets (Intel TGL PRM / Linux i915)
namespace PhyReg {
constexpr uint32_t kPhyABase            = 0x162000U;
constexpr uint32_t kPhyBBase            = 0x163000U;
constexpr uint32_t kPhyMiscA            = 0x162400U;
constexpr uint32_t kPhyMiscB            = 0x163400U;
constexpr uint32_t kIclDpclkaCfgcr0     = 0x164280U;
} // namespace PhyReg

struct PhyChannelConfig {
    PhyId      phy           = PhyId::None;
    DdiId      ddi           = DdiId::None;
    DpllId     dpll          = DpllId::None;
    DpLinkRate linkRate      = DpLinkRate::Unknown;
    uint8_t    laneCount     = 0;
    uint8_t    voltageSwing  = 0; // 0..3
    uint8_t    preEmphasis   = 0; // 0..3
};

struct PhyChannelState {
    PhyChannelConfig config {};
    bool             prereqsValid    = false;
    bool             prepared        = false;
    bool             hardwareWritten = false; // Always false while PHY MMIO writes are disabled
    const char      *statusReason    = "uninitialized";
};

// Combo PHY & DDI physical channel preparation model for Tiger Lake-U.
class IntelXePHY {
public:
    IntelXePHY() = default;

    static bool isValidSwingPreEmph(uint8_t swing, uint8_t preEmph);
    static uint32_t phyMiscOffset(PhyId phy);
    static bool checkPrerequisites(const DisplayHardwareSnapshot &hwSnap,
                                   const PhyChannelConfig &cfg);

    bool prepareChannel(const DisplayHardwareSnapshot &hwSnap, const PhyChannelConfig &cfg);
    void reset();

    // Brings up eDP DDI-A via DPCD + Link Training only when DDI_BUF_CTL_A is disabled (e.g. wake).
    static bool ensureEdpLinkActive(IMmioAccessor &mmio, IAuxTransport &aux,
                                    const DisplayHardwareSnapshot &hwSnap);

    bool isHardwareMutationEnabled() const { return false; }
    const PhyChannelState &state() const { return fState; }

private:
    PhyChannelState fState {};
};

} // namespace IntelXe
