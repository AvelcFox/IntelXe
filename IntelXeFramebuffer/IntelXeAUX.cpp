#include "IntelXeAUX.hpp"
#include "IntelXeMMIO.hpp"
#include "IntelXeRegisters.hpp"

#ifdef KERNEL
#include <IOKit/IOLib.h>
#define XE_AUX_LOG(fmt, ...) IOLog("IntelXeAUX: " fmt "\n", ##__VA_ARGS__)
#else
#include <cstdio>
#define XE_AUX_LOG(fmt, ...) std::printf("IntelXeAUX: " fmt "\n", ##__VA_ARGS__)
#endif

namespace IntelXe {

size_t AuxPacketCodec::pack(const AuxRequest &req, uint32_t outWords[5]) {
    // AUX carries a 20-bit address. Reject invalid input instead of silently
    // truncating the upper bits into the four-bit address field in byte 0.
    if (!outWords || req.address > 0xFFFFFU ||
        req.txSize > kDpAuxMaxPayloadBytes || req.rxSize > kDpAuxMaxPayloadBytes) {
        return 0;
    }

    for (size_t w = 0; w < 5; ++w) {
        outWords[w] = 0;
    }

    const bool isNative = (req.cmd & 0x08U) != 0;
    const bool isRead   = (req.cmd & 0x01U) != 0;
    const uint8_t cmdByte = static_cast<uint8_t>(
        (req.cmd & 0x0FU) | ((!isNative && req.mot) ? 0x04U : 0x00U));

    uint8_t buf[kDpAuxMaxPacketBytes] = {};
    buf[0] = static_cast<uint8_t>(
        ((static_cast<uint32_t>(cmdByte) & 0x0FU) << 4) |
        ((req.address >> 16) & 0x0FU));
    buf[1] = static_cast<uint8_t>((req.address >> 8) & 0xFFU);
    buf[2] = static_cast<uint8_t>(req.address & 0xFFU);

    size_t totalBytes = 3;
    if (!isRead && req.txSize > 0 && req.txData != nullptr) {
        // Write with 1..16 bytes payload: 4-byte header + payload
        const size_t clamped = (req.txSize > kDpAuxMaxPayloadBytes) ? kDpAuxMaxPayloadBytes : req.txSize;
        buf[3] = static_cast<uint8_t>(clamped - 1U);
        for (size_t i = 0; i < clamped; ++i) {
            buf[4 + i] = req.txData[i];
        }
        totalBytes = 4 + clamped;
    } else if (isRead && req.rxSize > 0) {
        // Read 1..16 bytes: 4-byte header, buf[3] = rxSize - 1
        const size_t clamped = (req.rxSize > kDpAuxMaxPayloadBytes) ? kDpAuxMaxPayloadBytes : req.rxSize;
        buf[3] = static_cast<uint8_t>(clamped - 1U);
        totalBytes = 4;
    } else if (!isNative && req.txSize == 0 && req.rxSize == 0) {
        // Zero-length I2C-over-AUX address-only / STOP transaction: 3-byte header
        totalBytes = 3;
    } else {
        return 0;
    }

    for (size_t w = 0; w < 5; ++w) {
        const size_t idx = w * 4;
        outWords[w] = (static_cast<uint32_t>(buf[idx])     << 24) |
                      (static_cast<uint32_t>(buf[idx + 1]) << 16) |
                      (static_cast<uint32_t>(buf[idx + 2]) << 8)  |
                      (static_cast<uint32_t>(buf[idx + 3]));
    }
    return totalBytes;
}

void AuxPacketCodec::unpack(const uint32_t inWords[5], size_t byteCount, uint8_t *outBytes) {
    if (!inWords || !outBytes || byteCount == 0) {
        return;
    }
    const size_t limit = (byteCount > kDpAuxMaxPacketBytes) ? kDpAuxMaxPacketBytes : byteCount;
    for (size_t i = 0; i < limit; ++i) {
        const uint32_t w = inWords[i / 4];
        const unsigned shift = static_cast<unsigned>(24U - (i % 4) * 8U);
        outBytes[i] = static_cast<uint8_t>((w >> shift) & 0xFFU);
    }
}

AuxStatus AuxPacketCodec::decodeReply(uint8_t rawReplyByte, bool isI2c) {
    // Wire format (VESA DP Spec): bits [3:0] must be 0
    if ((rawReplyByte & 0x0FU) != 0U) {
        return AuxStatus::MalformedReply;
    }

    const uint8_t nativeCode = (rawReplyByte >> 4) & 0x03U;
    if (!isI2c) {
        if ((rawReplyByte & 0xC0U) != 0U) {
            return AuxStatus::MalformedReply;
        }
        switch (nativeCode) {
            case 0x0: return AuxStatus::Ok;
            case 0x1: return AuxStatus::Nack;
            case 0x2: return AuxStatus::Defer;
            default:  return AuxStatus::MalformedReply;
        }
    }

    // For I2C-over-AUX, Native reply [5:4] must be ACK (0) unless the bridge itself NACKed/DEFERred
    if (nativeCode == 0x1) return AuxStatus::Nack;
    if (nativeCode == 0x2) return AuxStatus::Defer;
    if (nativeCode == 0x3) return AuxStatus::MalformedReply;

    const uint8_t i2cCode = (rawReplyByte >> 6) & 0x03U;
    switch (i2cCode) {
        case 0x0: return AuxStatus::Ok;
        case 0x1: return AuxStatus::Nack;
        case 0x2: return AuxStatus::Defer;
        default:  return AuxStatus::MalformedReply;
    }
}

AuxStatus AuxPacketCodec::decodeCtlStatus(uint32_t ctlValue, size_t &outRxByteCount) {
    outRxByteCount = 0;
    if ((ctlValue & Regs::kDpAuxCtlSendBusy) != 0U) {
        return AuxStatus::Busy;
    }
    if ((ctlValue & Regs::kDpAuxCtlTimeoutError) != 0U) {
        return AuxStatus::Timeout;
    }
    if ((ctlValue & Regs::kDpAuxCtlReceiveError) != 0U) {
        return AuxStatus::ReceiveError;
    }
    if ((ctlValue & Regs::kDpAuxCtlDone) == 0U) {
        return AuxStatus::MalformedReply;
    }
    outRxByteCount = (ctlValue & Regs::kDpAuxCtlMsgSizeMask) >> Regs::kDpAuxCtlMsgSizeShift;
    return AuxStatus::Ok;
}

AuxStatus IntelXeAUX::performTransaction(const AuxRequest &req, AuxReply &outReply) {
    outReply = {};

    if (req.txSize > kDpAuxMaxPayloadBytes || req.rxSize > kDpAuxMaxPayloadBytes) {
        outReply.status = AuxStatus::InvalidArg;
        return AuxStatus::InvalidArg;
    }

    if (!fHardwareEnabled || !fPrereqsVerified || !fMmio || !fMmio->isWritable()) {
        XE_AUX_LOG("performTransaction(cmd=0x%02x, addr=0x%05x, tx=%zu, rx=%zu) blocked: read-only policy",
                   req.cmd, req.address, req.txSize, req.rxSize);
        outReply.status = AuxStatus::Disabled;
        return AuxStatus::Disabled;
    }

    // 1. Ensure channel is not busy before writing payload
    uint32_t ctl = 0;
    if (!fMmio->read32(Regs::kDdiAuxCtlA, ctl)) {
        outReply.status = AuxStatus::ReceiveError;
        return AuxStatus::ReceiveError;
    }
    if ((ctl & Regs::kDpAuxCtlSendBusy) != 0U) {
        outReply.status = AuxStatus::Busy;
        return AuxStatus::Busy;
    }

    // 2. Pack header + payload into DDI_AUX_DATA_A[0..4]
    uint32_t words[5] {};
    const size_t txBytes = AuxPacketCodec::pack(req, words);
    if (txBytes == 0 || txBytes > kDpAuxMaxPacketBytes) {
        outReply.status = AuxStatus::InvalidArg;
        return AuxStatus::InvalidArg;
    }
    for (size_t i = 0; i < 5; ++i) {
        if (!fMmio->write32(Regs::kDdiAuxDataA0 + static_cast<uint32_t>(i * 4U), words[i])) {
            outReply.status = AuxStatus::ReceiveError;
            return AuxStatus::ReceiveError;
        }
    }

    // 3. Trigger transaction via DDI_AUX_CTL_A (clear sticky status bits, set msg size & 4ms timeout)
    const uint32_t sendCtl =
        Regs::kDpAuxCtlSendBusy |
        Regs::kDpAuxCtlDone |
        Regs::kDpAuxCtlTimeoutError |
        Regs::kDpAuxCtlReceiveError |
        Regs::kDpAuxCtlTimeoutMax |
        ((static_cast<uint32_t>(txBytes) << Regs::kDpAuxCtlMsgSizeShift) & Regs::kDpAuxCtlMsgSizeMask) |
        ((23U << 5) & Regs::kDpAuxCtlFwSyncPulseMask) |
        (31U & Regs::kDpAuxCtlSyncPulseMask);

    if (!fMmio->write32(Regs::kDdiAuxCtlA, sendCtl)) {
        outReply.status = AuxStatus::ReceiveError;
        return AuxStatus::ReceiveError;
    }

    // 4. Poll for completion (bounded iterations)
    AuxStatus ctlSt = AuxStatus::Busy;
    size_t rxBytes  = 0;
    for (uint32_t iter = 0; iter < kMaxPollIterations; ++iter) {
        if (!fMmio->read32(Regs::kDdiAuxCtlA, ctl)) {
            outReply.status = AuxStatus::ReceiveError;
            return AuxStatus::ReceiveError;
        }
        if ((ctl & Regs::kDpAuxCtlSendBusy) == 0U) {
            ctlSt = AuxPacketCodec::decodeCtlStatus(ctl, rxBytes);
            break;
        }
    }

    if (ctlSt == AuxStatus::Busy) {
        outReply.status = AuxStatus::Timeout;
        return AuxStatus::Timeout;
    }
    const uint32_t w1cClear =
        (sendCtl & ~Regs::kDpAuxCtlSendBusy) |
        Regs::kDpAuxCtlDone |
        Regs::kDpAuxCtlTimeoutError |
        Regs::kDpAuxCtlReceiveError;

    if (ctlSt != AuxStatus::Ok) {
        // Clear W1C sticky status bits without RMW on SEND_BUSY
        fMmio->write32(Regs::kDdiAuxCtlA, w1cClear);
        outReply.status = ctlSt;
        return ctlSt;
    }

    if (rxBytes == 0 || rxBytes > kDpAuxMaxPacketBytes) {
        fMmio->write32(Regs::kDdiAuxCtlA, w1cClear);
        outReply.status = AuxStatus::MalformedReply;
        return AuxStatus::MalformedReply;
    }

    uint32_t rxWords[5] {};
    for (size_t i = 0; i < 5; ++i) {
        if (!fMmio->read32(Regs::kDdiAuxDataA0 + static_cast<uint32_t>(i * 4U), rxWords[i])) {
            outReply.status = AuxStatus::ReceiveError;
            return AuxStatus::ReceiveError;
        }
    }

    // Clear DONE W1C bit without RMW on SEND_BUSY
    fMmio->write32(Regs::kDdiAuxCtlA, w1cClear);

    uint8_t rawBuf[kDpAuxMaxPacketBytes] {};
    AuxPacketCodec::unpack(rxWords, rxBytes, rawBuf);
    outReply.rawReply = rawBuf[0];

    const bool isI2c = ((req.cmd & 0x08U) == 0U);
    outReply.status  = AuxPacketCodec::decodeReply(rawBuf[0], isI2c);
    if (outReply.status == AuxStatus::Ok && rxBytes > 1U) {
        const size_t payloadLen = rxBytes - 1U;
        outReply.rxSize = (payloadLen > kDpAuxMaxPayloadBytes) ? kDpAuxMaxPayloadBytes : payloadLen;
        for (size_t i = 0; i < outReply.rxSize; ++i) {
            outReply.rxData[i] = rawBuf[1U + i];
        }
    }
    return outReply.status;
}

AuxRequest I2cOverAux::buildEdidOffsetWrite(uint8_t offset, uint8_t *offsetStorage) {
    if (offsetStorage) {
        *offsetStorage = offset;
    }
    AuxRequest req {};
    req.cmd     = static_cast<uint8_t>(AuxCmd::I2cWrite);
    req.address = kEdidI2cAddress;
    req.txData  = offsetStorage;
    req.txSize  = 1;
    req.rxSize  = 0;
    req.mot     = true;
    return req;
}

AuxRequest I2cOverAux::buildEdidChunkRead(size_t chunkLen, bool mot) {
    AuxRequest req {};
    req.cmd     = static_cast<uint8_t>(AuxCmd::I2cRead);
    req.address = kEdidI2cAddress;
    req.txData  = nullptr;
    req.txSize  = 0;
    req.rxSize  = (chunkLen > kDpAuxMaxPayloadBytes) ? kDpAuxMaxPayloadBytes : chunkLen;
    req.mot     = mot;
    return req;
}

AuxRequest I2cOverAux::buildZeroLengthStop() {
    AuxRequest req {};
    req.cmd     = static_cast<uint8_t>(AuxCmd::I2cWrite);
    req.address = kEdidI2cAddress;
    req.txData  = nullptr;
    req.txSize  = 0;
    req.rxSize  = 0;
    req.mot     = false;
    return req;
}

} // namespace IntelXe
