#pragma once

#include <stdint.h>
#include <stddef.h>
#include "IntelXeAUX.hpp"

namespace IntelXe {

// VESA DPCD Register Offsets & Bitfields
namespace DpcdReg {
constexpr uint32_t kDpcdRev                = 0x00000;
constexpr uint32_t kMaxLinkRate            = 0x00001;
constexpr uint32_t kMaxLaneCount           = 0x00002;
constexpr uint32_t kMaxDownspread          = 0x00003;
constexpr uint32_t kEdpConfigurationCap    = 0x0000D;

constexpr uint32_t kLinkBwSet              = 0x00100;
constexpr uint32_t kLaneCountSet           = 0x00101;
constexpr uint32_t kTrainingPatternSet     = 0x00102;
constexpr uint32_t kTrainingLane0Set       = 0x00103;

constexpr uint32_t kLane01Status           = 0x00202;
constexpr uint32_t kLane23Status           = 0x00203;
constexpr uint32_t kLaneAlignStatusUpdated = 0x00204;
constexpr uint32_t kAdjustRequestLane01    = 0x00206;
constexpr uint32_t kAdjustRequestLane23    = 0x00207;

constexpr uint8_t  kMaxLaneCountMask       = 0x1FU;
constexpr uint8_t  kTps3SupportedBit       = (1U << 6);
constexpr uint8_t  kEnhancedFrameCapBit    = (1U << 7);
constexpr uint8_t  kTps4SupportedBit       = (1U << 7);
constexpr uint8_t  kNoAuxHandshakeBit      = (1U << 6);
constexpr uint8_t  kEdpAssrCapBit          = (1U << 0);

constexpr uint8_t  kTrainingPatternDisable = 0x00U;
constexpr uint8_t  kTrainingPattern1       = 0x01U;
constexpr uint8_t  kTrainingPattern2       = 0x02U;
constexpr uint8_t  kTrainingPattern3       = 0x03U;
constexpr uint8_t  kScramblingDisableBit   = (1U << 5);

constexpr uint8_t  kLaneCrDoneBit          = (1U << 0);
constexpr uint8_t  kLaneChannelEqDoneBit   = (1U << 1);
constexpr uint8_t  kLaneSymbolLockedBit    = (1U << 2);
constexpr uint8_t  kInterlaneAlignDoneBit  = (1U << 0);
} // namespace DpcdReg

constexpr size_t   kDpcdCapSize            = 16;
constexpr uint32_t kMaxCrRetries           = 5;
constexpr uint32_t kMaxEqRetries           = 5;

enum class DpLinkRate : uint8_t {
    Unknown = 0x00,
    Rbr     = 0x06, // 1.62 Gbps/lane
    Hbr     = 0x0A, // 2.70 Gbps/lane
    Hbr2    = 0x14, // 5.40 Gbps/lane
    Hbr3    = 0x1E  // 8.10 Gbps/lane
};

struct DpcdCapabilities {
    uint8_t    dpcdRev         = 0;
    DpLinkRate maxLinkRate     = DpLinkRate::Unknown;
    uint32_t   maxLinkRateKhz  = 0; // Per-lane symbol/bit rate in KHz (e.g. 270000 for HBR)
    uint8_t    maxLaneCount    = 0;
    bool       enhancedFraming = false;
    bool       tps3Supported   = false;
    bool       tps4Supported   = false;
    bool       fastLinkTrain   = false;
    bool       assrSupported   = false;
    bool       valid           = false;
};

class IntelXeDPCD {
public:
    static uint32_t linkRateCodeToKhz(uint8_t code);
    static DpLinkRate parseLinkRate(uint8_t code);
    static bool parseCapabilities(const uint8_t rawCaps[kDpcdCapSize], DpcdCapabilities &outCaps);
    static AuxStatus readCapabilities(IAuxTransport &aux, DpcdCapabilities &outCaps);
};

enum class LinkTrainingState : uint8_t {
    Idle = 0,
    ClockRecovery,
    ChannelEqualization,
    Trained,
    Failed
};

struct LinkTrainingConfig {
    DpLinkRate linkRate        = DpLinkRate::Hbr;
    uint8_t    laneCount       = 2;
    bool       enhancedFraming = true;
    bool       tps3Supported   = false;
    uint8_t    initialSwing    = 0; // 0..3
    uint8_t    initialPreEmph  = 0; // 0..3
};

struct LinkTrainingResult {
    LinkTrainingState state          = LinkTrainingState::Idle;
    AuxStatus         lastAuxStatus  = AuxStatus::Disabled;
    uint8_t           finalSwing[4] {};
    uint8_t           finalPreEmph[4] {};
    uint32_t          crIterations   = 0;
    uint32_t          eqIterations   = 0;
    bool              crPassed       = false;
    bool              eqPassed       = false;
};

// DisplayPort / eDP Link Training state machine using IAuxTransport.
// Hardware IAuxTransport (IntelXeAUX) returns AuxStatus::Disabled, preventing hardware mutations.
class IntelXeLinkTraining {
public:
    static bool validateConfig(const LinkTrainingConfig &cfg, const DpcdCapabilities &caps);
    static LinkTrainingResult run(IAuxTransport &aux, const LinkTrainingConfig &cfg);

private:
    static AuxStatus auxWriteBytes(IAuxTransport &aux, uint32_t addr,
                                   const uint8_t *data, size_t len);
    static AuxStatus auxReadBytes(IAuxTransport &aux, uint32_t addr,
                                  uint8_t *outData, size_t len);
    static void encodeLaneSettings(const uint8_t swing[4], const uint8_t preEmph[4],
                                   uint8_t laneCount, uint8_t outBytes[4]);
    static bool allLanesCrDone(const uint8_t status[2], uint8_t laneCount);
    static bool allLanesEqDone(const uint8_t status[3], uint8_t laneCount);
    static void extractAdjustRequests(const uint8_t adj[2], uint8_t laneCount,
                                      uint8_t outSwing[4], uint8_t outPreEmph[4]);
};

} // namespace IntelXe
