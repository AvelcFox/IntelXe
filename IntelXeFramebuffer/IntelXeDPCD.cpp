#include "IntelXeDPCD.hpp"

namespace IntelXe {

// --- IntelXeDPCD ---

uint32_t IntelXeDPCD::linkRateCodeToKhz(uint8_t code) {
    switch (code) {
        case 0x06U: return 162000U; // RBR: 1.62 Gbps
        case 0x0AU: return 270000U; // HBR: 2.70 Gbps
        case 0x14U: return 540000U; // HBR2: 5.40 Gbps
        case 0x1EU: return 810000U; // HBR3: 8.10 Gbps
        default:    return 0U;
    }
}

DpLinkRate IntelXeDPCD::parseLinkRate(uint8_t code) {
    switch (code) {
        case 0x06U: return DpLinkRate::Rbr;
        case 0x0AU: return DpLinkRate::Hbr;
        case 0x14U: return DpLinkRate::Hbr2;
        case 0x1EU: return DpLinkRate::Hbr3;
        default:    return DpLinkRate::Unknown;
    }
}

bool IntelXeDPCD::parseCapabilities(const uint8_t rawCaps[kDpcdCapSize],
                                    DpcdCapabilities &outCaps) {
    outCaps = {};
    if (!rawCaps) {
        return false;
    }

    const uint8_t rev      = rawCaps[0x00];
    const uint8_t rateCode = rawCaps[0x01];
    const uint8_t laneByte = rawCaps[0x02];
    const uint8_t maxLanes = laneByte & DpcdReg::kMaxLaneCountMask;
    const DpLinkRate rate  = parseLinkRate(rateCode);

    if (rev < 0x10U || rate == DpLinkRate::Unknown ||
        (maxLanes != 1U && maxLanes != 2U && maxLanes != 4U)) {
        return false;
    }

    outCaps.dpcdRev         = rev;
    outCaps.maxLinkRate     = rate;
    outCaps.maxLinkRateKhz  = linkRateCodeToKhz(rateCode);
    outCaps.maxLaneCount    = maxLanes;
    outCaps.enhancedFraming = (laneByte & DpcdReg::kEnhancedFrameCapBit) != 0;
    outCaps.tps3Supported   = (laneByte & DpcdReg::kTps3SupportedBit) != 0;
    outCaps.tps4Supported   = (rawCaps[0x03] & DpcdReg::kTps4SupportedBit) != 0;
    outCaps.fastLinkTrain   = (rawCaps[0x03] & DpcdReg::kNoAuxHandshakeBit) != 0;
    outCaps.assrSupported   = (rawCaps[0x0D] & DpcdReg::kEdpAssrCapBit) != 0;
    outCaps.valid           = true;
    return true;
}

AuxStatus IntelXeDPCD::readCapabilities(IAuxTransport &aux, DpcdCapabilities &outCaps) {
    outCaps = {};

    AuxRequest req {};
    req.cmd     = static_cast<uint8_t>(AuxCmd::NativeRead);
    req.address = DpcdReg::kDpcdRev;
    req.rxSize  = kDpcdCapSize;

    AuxReply reply {};
    AuxStatus st = AuxStatus::Disabled;
    for (uint32_t attempt = 0; attempt < kDpAuxMaxDeferRetries; ++attempt) {
        reply = {};
        st = aux.performTransaction(req, reply);
        if (st != AuxStatus::Defer) {
            break;
        }
    }

    if (st != AuxStatus::Ok) {
        return st;
    }
    if (reply.rxSize < kDpcdCapSize) {
        return AuxStatus::MalformedReply;
    }
    if (!parseCapabilities(reply.rxData, outCaps)) {
        return AuxStatus::MalformedReply;
    }
    return AuxStatus::Ok;
}

// --- IntelXeLinkTraining ---

bool IntelXeLinkTraining::validateConfig(const LinkTrainingConfig &cfg,
                                         const DpcdCapabilities &caps) {
    if (!caps.valid) {
        return false;
    }
    if (cfg.laneCount != 1U && cfg.laneCount != 2U && cfg.laneCount != 4U) {
        return false;
    }
    if (cfg.laneCount > caps.maxLaneCount) {
        return false;
    }
    const uint32_t reqKhz = IntelXeDPCD::linkRateCodeToKhz(static_cast<uint8_t>(cfg.linkRate));
    if (reqKhz == 0 || reqKhz > caps.maxLinkRateKhz) {
        return false;
    }
    if (cfg.initialSwing > 3U || cfg.initialPreEmph > 3U ||
        (cfg.initialSwing + cfg.initialPreEmph) > 3U) {
        return false;
    }
    return true;
}

AuxStatus IntelXeLinkTraining::auxWriteBytes(IAuxTransport &aux, uint32_t addr,
                                             const uint8_t *data, size_t len) {
    AuxRequest req {};
    req.cmd     = static_cast<uint8_t>(AuxCmd::NativeWrite);
    req.address = addr;
    req.txData  = data;
    req.txSize  = len;

    AuxReply reply {};
    AuxStatus st = AuxStatus::Disabled;
    for (uint32_t attempt = 0; attempt < kDpAuxMaxDeferRetries; ++attempt) {
        reply = {};
        st = aux.performTransaction(req, reply);
        if (st != AuxStatus::Defer) {
            return st;
        }
    }
    return st;
}

AuxStatus IntelXeLinkTraining::auxReadBytes(IAuxTransport &aux, uint32_t addr,
                                            uint8_t *outData, size_t len) {
    AuxRequest req {};
    req.cmd     = static_cast<uint8_t>(AuxCmd::NativeRead);
    req.address = addr;
    req.rxSize  = len;

    AuxReply reply {};
    AuxStatus st = AuxStatus::Disabled;
    for (uint32_t attempt = 0; attempt < kDpAuxMaxDeferRetries; ++attempt) {
        reply = {};
        st = aux.performTransaction(req, reply);
        if (st != AuxStatus::Defer) {
            break;
        }
    }
    if (st != AuxStatus::Ok) {
        return st;
    }
    if (reply.rxSize < len) {
        return AuxStatus::MalformedReply;
    }
    for (size_t i = 0; i < len; ++i) {
        outData[i] = reply.rxData[i];
    }
    return AuxStatus::Ok;
}

void IntelXeLinkTraining::encodeLaneSettings(const uint8_t swing[4], const uint8_t preEmph[4],
                                             uint8_t laneCount, uint8_t outBytes[4]) {
    for (uint8_t i = 0; i < 4U; ++i) {
        if (i < laneCount) {
            uint8_t val = (swing[i] & 0x03U) | ((preEmph[i] & 0x03U) << 3);
            if (swing[i] >= 3U) {
                val |= (1U << 2); // MAX_SWING_REACHED
            }
            if (preEmph[i] >= 3U) {
                val |= (1U << 5); // MAX_PRE_EMPHASIS_REACHED
            }
            outBytes[i] = val;
        } else {
            outBytes[i] = 0U;
        }
    }
}

bool IntelXeLinkTraining::allLanesCrDone(const uint8_t status[2], uint8_t laneCount) {
    for (uint8_t i = 0; i < laneCount; ++i) {
        const uint8_t byteVal = status[i / 2U];
        const uint8_t shift   = (i % 2U) * 4U;
        if (((byteVal >> shift) & DpcdReg::kLaneCrDoneBit) == 0) {
            return false;
        }
    }
    return true;
}

bool IntelXeLinkTraining::allLanesEqDone(const uint8_t status[3], uint8_t laneCount) {
    if ((status[2] & DpcdReg::kInterlaneAlignDoneBit) == 0) {
        return false;
    }
    const uint8_t reqMask = DpcdReg::kLaneCrDoneBit |
                            DpcdReg::kLaneChannelEqDoneBit |
                            DpcdReg::kLaneSymbolLockedBit;
    for (uint8_t i = 0; i < laneCount; ++i) {
        const uint8_t byteVal = status[i / 2U];
        const uint8_t shift   = (i % 2U) * 4U;
        if (((byteVal >> shift) & reqMask) != reqMask) {
            return false;
        }
    }
    return true;
}

void IntelXeLinkTraining::extractAdjustRequests(const uint8_t adj[2], uint8_t laneCount,
                                                uint8_t outSwing[4], uint8_t outPreEmph[4]) {
    for (uint8_t i = 0; i < laneCount && i < 4U; ++i) {
        const uint8_t byteVal = adj[i / 2U];
        const uint8_t shift   = (i % 2U) * 4U;
        outSwing[i]   = (byteVal >> shift) & 0x03U;
        outPreEmph[i] = (byteVal >> (shift + 2U)) & 0x03U;
        // DP requires voltage swing + pre-emphasis to remain <= 3.
        // Sink requests can encode combinations outside that transmitter limit.
        if (static_cast<uint8_t>(outSwing[i] + outPreEmph[i]) > 3U) {
            outPreEmph[i] = static_cast<uint8_t>(3U - outSwing[i]);
        }
    }
}

static inline bool isValidSwingPreEmph(uint8_t swing, uint8_t preEmph) {
    return swing <= 3U && preEmph <= 3U && static_cast<uint8_t>(swing + preEmph) <= 3U;
}

LinkTrainingResult IntelXeLinkTraining::run(IAuxTransport &aux, const LinkTrainingConfig &cfg) {
    LinkTrainingResult res {};
    if ((cfg.laneCount != 1U && cfg.laneCount != 2U && cfg.laneCount != 4U) ||
        !isValidSwingPreEmph(cfg.initialSwing, cfg.initialPreEmph)) {
        res.state         = LinkTrainingState::Failed;
        res.lastAuxStatus = AuxStatus::InvalidArg;
        return res;
    }
    if (IntelXeDPCD::linkRateCodeToKhz(static_cast<uint8_t>(cfg.linkRate)) == 0) {
        res.state         = LinkTrainingState::Failed;
        res.lastAuxStatus = AuxStatus::InvalidArg;
        return res;
    }

    for (uint8_t i = 0; i < 4U; ++i) {
        res.finalSwing[i]   = cfg.initialSwing;
        res.finalPreEmph[i] = cfg.initialPreEmph;
    }

    // 1. Configure DP_LINK_BW_SET & DP_LANE_COUNT_SET
    uint8_t linkCfg[2] = {
        static_cast<uint8_t>(cfg.linkRate),
        static_cast<uint8_t>(cfg.laneCount | (cfg.enhancedFraming ? DpcdReg::kEnhancedFrameCapBit : 0U))
    };
    res.lastAuxStatus = auxWriteBytes(aux, DpcdReg::kLinkBwSet, linkCfg, sizeof(linkCfg));
    if (res.lastAuxStatus != AuxStatus::Ok) {
        res.state = LinkTrainingState::Failed;
        return res;
    }

    // 2. Clock Recovery (TPS1 + scrambling disabled)
    res.state = LinkTrainingState::ClockRecovery;
    const uint8_t tp1 = DpcdReg::kTrainingPattern1 | DpcdReg::kScramblingDisableBit;
    res.lastAuxStatus = auxWriteBytes(aux, DpcdReg::kTrainingPatternSet, &tp1, 1);
    if (res.lastAuxStatus != AuxStatus::Ok) {
        res.state = LinkTrainingState::Failed;
        return res;
    }

    for (uint32_t iter = 0; iter < kMaxCrRetries; ++iter) {
        ++res.crIterations;
        uint8_t laneBytes[4] {};
        encodeLaneSettings(res.finalSwing, res.finalPreEmph, cfg.laneCount, laneBytes);
        res.lastAuxStatus = auxWriteBytes(aux, DpcdReg::kTrainingLane0Set, laneBytes, cfg.laneCount);
        if (res.lastAuxStatus != AuxStatus::Ok) {
            break;
        }

        uint8_t status[3] {};
        res.lastAuxStatus = auxReadBytes(aux, DpcdReg::kLane01Status, status, 3);
        if (res.lastAuxStatus != AuxStatus::Ok) {
            break;
        }
        if (allLanesCrDone(status, cfg.laneCount)) {
            res.crPassed = true;
            break;
        }

        uint8_t adj[2] {};
        res.lastAuxStatus = auxReadBytes(aux, DpcdReg::kAdjustRequestLane01, adj, 2);
        if (res.lastAuxStatus != AuxStatus::Ok) {
            break;
        }
        extractAdjustRequests(adj, cfg.laneCount, res.finalSwing, res.finalPreEmph);
    }

    if (!res.crPassed) {
        const uint8_t tpOff = DpcdReg::kTrainingPatternDisable;
        auxWriteBytes(aux, DpcdReg::kTrainingPatternSet, &tpOff, 1);
        res.state = LinkTrainingState::Failed;
        return res;
    }

    // 3. Channel Equalization (TPS2 or TPS3 + scrambling disabled)
    res.state = LinkTrainingState::ChannelEqualization;
    const uint8_t eqPattern = (cfg.tps3Supported ? DpcdReg::kTrainingPattern3 : DpcdReg::kTrainingPattern2) |
                              DpcdReg::kScramblingDisableBit;
    res.lastAuxStatus = auxWriteBytes(aux, DpcdReg::kTrainingPatternSet, &eqPattern, 1);
    if (res.lastAuxStatus != AuxStatus::Ok) {
        const uint8_t tpOff = DpcdReg::kTrainingPatternDisable;
        auxWriteBytes(aux, DpcdReg::kTrainingPatternSet, &tpOff, 1);
        res.state = LinkTrainingState::Failed;
        return res;
    }

    for (uint32_t iter = 0; iter < kMaxEqRetries; ++iter) {
        ++res.eqIterations;
        uint8_t laneBytes[4] {};
        encodeLaneSettings(res.finalSwing, res.finalPreEmph, cfg.laneCount, laneBytes);
        res.lastAuxStatus = auxWriteBytes(aux, DpcdReg::kTrainingLane0Set, laneBytes, cfg.laneCount);
        if (res.lastAuxStatus != AuxStatus::Ok) {
            break;
        }

        uint8_t status[3] {};
        res.lastAuxStatus = auxReadBytes(aux, DpcdReg::kLane01Status, status, 3);
        if (res.lastAuxStatus != AuxStatus::Ok) {
            break;
        }
        if (allLanesEqDone(status, cfg.laneCount)) {
            res.eqPassed = true;
            break;
        }

        uint8_t adj[2] {};
        res.lastAuxStatus = auxReadBytes(aux, DpcdReg::kAdjustRequestLane01, adj, 2);
        if (res.lastAuxStatus != AuxStatus::Ok) {
            break;
        }
        extractAdjustRequests(adj, cfg.laneCount, res.finalSwing, res.finalPreEmph);
    }

    // Always clear training pattern on exit (normal completion or recovery)
    const uint8_t tpOff = DpcdReg::kTrainingPatternDisable;
    const AuxStatus clearSt = auxWriteBytes(aux, DpcdReg::kTrainingPatternSet, &tpOff, 1);
    if (res.eqPassed && clearSt == AuxStatus::Ok) {
        res.state = LinkTrainingState::Trained;
    } else {
        if (clearSt != AuxStatus::Ok) {
            res.lastAuxStatus = clearSt;
        }
        res.state = LinkTrainingState::Failed;
    }
    return res;
}

} // namespace IntelXe
