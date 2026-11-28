#pragma once

#include <stdint.h>
#include <stddef.h>

namespace IntelXe {

class IMmioAccessor;

// DP AUX / I2C-over-AUX constants (VESA DP 1.4 & Linux intel_dp_aux.c)
constexpr size_t   kDpAuxMaxPayloadBytes  = 16;
constexpr size_t   kDpAuxMaxPacketBytes   = 20; // 4-byte header + 16-byte payload (5 x 32-bit regs)
constexpr uint32_t kDpAuxDefaultTimeoutUs = 4000;
constexpr uint32_t kDpAuxMaxDeferRetries  = 32;
constexpr uint8_t  kEdidI2cAddress        = 0x50;

// DP AUX request commands (bits 3:0 of byte 0)
enum class AuxCmd : uint8_t {
    I2cWrite             = 0x0,
    I2cRead              = 0x1,
    I2cWriteStatusUpdate = 0x2,
    I2cMot               = 0x4, // Middle-of-Transaction flag
    NativeWrite          = 0x8,
    NativeRead           = 0x9
};

enum class AuxStatus : uint8_t {
    Ok = 0,
    Nack,
    Defer,
    Timeout,
    ReceiveError,
    MalformedReply,
    Busy,
    InvalidArg,
    Disabled // Stage 2.4.0.1: hardware AUX transactions disabled by safety policy
};

struct AuxRequest {
    uint8_t  cmd     = 0;
    uint32_t address = 0;
    const uint8_t *txData = nullptr;
    size_t   txSize  = 0;       // 0..16 bytes for write payload
    size_t   rxSize  = 0;       // 0..16 bytes expected for read; 0 for zero-length I2C STOP
    bool     mot     = false;
};

struct AuxReply {
    AuxStatus status   = AuxStatus::Disabled;
    uint8_t   rawReply = 0;
    uint8_t   rxData[kDpAuxMaxPayloadBytes] {};
    size_t    rxSize   = 0;
};

// 1. AUX Packet & Status Codec (pure, hardware-independent)
class AuxPacketCodec {
public:
    static size_t pack(const AuxRequest &req, uint32_t outWords[5]);
    static void unpack(const uint32_t inWords[5], size_t byteCount, uint8_t *outBytes);

    // Decode raw wire reply byte (rxbuf[0]):
    //   Native reply in bits [5:4], I2C-over-AUX reply in bits [7:6].
    static AuxStatus decodeReply(uint8_t rawReplyByte, bool isI2c);

    // Decode DDI_AUX_CTL_A status bits (DONE, TIME_OUT_ERROR, RECEIVE_ERROR, SEND_BUSY).
    static AuxStatus decodeCtlStatus(uint32_t ctlValue, size_t &outRxByteCount);
};

// 2. AUX Transport interface (hardware boundary)
// Non-virtual destructor avoids emitting global operator delete (__ZdlPv) in XNU libkern.
class IAuxTransport {
public:
    virtual AuxStatus performTransaction(const AuxRequest &req, AuxReply &outReply) = 0;

protected:
    ~IAuxTransport() = default;
};

// Hardware AUX Transport (disabled by default; opt-in via attachMmio + setHardwareEnabled + prereqs)
class IntelXeAUX final : public IAuxTransport {
public:
    static constexpr uint32_t kMaxPollIterations = 200U;

    IntelXeAUX() = default;
    ~IntelXeAUX() = default;

    void attachMmio(IMmioAccessor *mmio) { fMmio = mmio; }
    void setHardwareEnabled(bool enabled) { fHardwareEnabled = enabled; }
    void setPrerequisitesVerified(bool verified) { fPrereqsVerified = verified; }
    bool isHardwareActive() const { return fHardwareEnabled && fPrereqsVerified && fMmio != nullptr; }

    AuxStatus performTransaction(const AuxRequest &req, AuxReply &outReply) override;

private:
    IMmioAccessor *fMmio            = nullptr;
    bool           fHardwareEnabled = false;
    bool           fPrereqsVerified = false;
};

// 3. I2C-over-AUX Protocol helpers (pure request builders)
class I2cOverAux {
public:
    static AuxRequest buildEdidOffsetWrite(uint8_t offset, uint8_t *offsetStorage);
    static AuxRequest buildEdidChunkRead(size_t chunkLen, bool mot);
    static AuxRequest buildZeroLengthStop();
};

} // namespace IntelXe
