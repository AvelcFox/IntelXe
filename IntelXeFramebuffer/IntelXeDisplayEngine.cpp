#include "IntelXeDisplayEngine.hpp"
#include <string.h>

namespace IntelXe {

namespace {

AuxStatus executeWithDeferRetry(IAuxTransport &aux, const AuxRequest &req, AuxReply &reply) {
    for (uint32_t attempt = 0; attempt < kDpAuxMaxDeferRetries; ++attempt) {
        const AuxStatus st = aux.performTransaction(req, reply);
        if (st != AuxStatus::Defer) {
            return st;
        }
    }
    return AuxStatus::Defer;
}

} // namespace

void IntelXeDisplayEngine::reset() {
    fState  = PipelineState::Uninitialized;
    fEdp    = {};
    fDeSnap = {};
    fHwSnap = {};
    fEdid   = {};
    fModes.clear();
    memset(fEdidRaw, 0, sizeof(fEdidRaw));
}

bool IntelXeDisplayEngine::ingestSnapshots(const DisplayEngineSnapshot &deSnap,
                                           const DisplayHardwareSnapshot &hwSnap) {
    fDeSnap = deSnap;
    fHwSnap = hwSnap;

    if (deSnap.integrity == SnapshotIntegrity::Unavailable) {
        fState = PipelineState::Error;
        return false;
    }

    fEdp.auxReady         = (hwSnap.auxPowerWell.status == DiagStatus::Valid &&
                             hwSnap.auxPowerWell.anyActive);
    fEdp.panelPowerOn     = hwSnap.pps.panelPowerOn;
    fEdp.ddiBufferEnabled = hwSnap.ddiBufferState.bufferEnabled;
    fState                = PipelineState::HardwareProbed;
    return true;
}

AuxStatus IntelXeDisplayEngine::readEdidBlockOverAux(IAuxTransport &aux, uint8_t blockIndex,
                                                      uint8_t outBlock[kEdidBlockSize]) {
    if (!outBlock || blockIndex > 1U) {
        return AuxStatus::InvalidArg;
    }

    uint8_t offsetStorage = static_cast<uint8_t>(blockIndex * kEdidBlockSize);
    AuxReply reply {};

    // 1. Write 1-byte I2C offset with MOT=1
    const AuxRequest offReq = I2cOverAux::buildEdidOffsetWrite(offsetStorage, &offsetStorage);
    AuxStatus st = executeWithDeferRetry(aux, offReq, reply);
    if (st != AuxStatus::Ok) {
        return st;
    }

    // 2. Read 128 bytes in 16-byte chunks
    for (size_t off = 0; off < kEdidBlockSize; off += kDpAuxMaxPayloadBytes) {
        const bool isLast = (off + kDpAuxMaxPayloadBytes >= kEdidBlockSize);
        const AuxRequest rdReq = I2cOverAux::buildEdidChunkRead(kDpAuxMaxPayloadBytes, !isLast);
        st = executeWithDeferRetry(aux, rdReq, reply);
        if (st != AuxStatus::Ok) {
            return st;
        }
        if (reply.rxSize < kDpAuxMaxPayloadBytes) {
            return AuxStatus::MalformedReply;
        }
        memcpy(outBlock + off, reply.rxData, kDpAuxMaxPayloadBytes);
    }

    // 3. Zero-length I2C STOP
    const AuxRequest stopReq = I2cOverAux::buildZeroLengthStop();
    st = executeWithDeferRetry(aux, stopReq, reply);
    return st;
}

bool IntelXeDisplayEngine::configureFromEdid(const uint8_t *edidBytes, size_t edidLen) {
    fEdp.edidAttempted = true;
    if (!edidBytes || edidLen < kEdidBlockSize) {
        return false;
    }

    EdidInfo parsed {};
    if (!IntelXeEDID::parseFull(edidBytes, edidLen, parsed)) {
        return false;
    }

    if (!fModes.buildFromEdid(parsed)) {
        return false;
    }

    memcpy(fEdidRaw, edidBytes, kEdidBlockSize);
    fEdid              = parsed;
    fEdp.edidAvailable = true;
    fState             = PipelineState::EdidReady;

    const DisplayModeDesc *def = fModes.defaultMode();
    if (def) {
        fEdp.currentModeId = def->modeId;
        fState             = PipelineState::ModeConfigured;
    }
    return true;
}

bool IntelXeDisplayEngine::configureFromProbedSnapshot() {
    if (!fModes.buildFromHardwareSnapshot(fDeSnap)) {
        return false;
    }
    const DisplayModeDesc *def = fModes.defaultMode();
    if (!def) {
        return false;
    }
    fEdp.currentModeId = def->modeId;
    fState             = PipelineState::ModeConfigured;
    return true;
}

void IntelXeDisplayEngine::addScaledLaptopModes() {
    const DisplayModeDesc *def = fModes.defaultMode();
    if (!def || def->width == 0U || def->height == 0U) {
        return;
    }
    fModes.addScaledLaptopModes(def->width, def->height, def->refresh16_16);
}

bool IntelXeDisplayEngine::selectMode(uint32_t modeId) {
    const DisplayModeDesc *m = fModes.findById(modeId);
    if (!m) {
        return false;
    }
    fEdp.currentModeId = m->modeId;
    fState             = PipelineState::ModeConfigured;
    return true;
}

} // namespace IntelXe
