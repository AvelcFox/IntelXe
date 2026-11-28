#include "../IntelXeFramebuffer/IntelXeAUX.hpp"
#include "../IntelXeFramebuffer/IntelXeRegisters.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace IntelXe;

int main() {
    // 1. Native AUX ACK / NACK / DEFER
    assert(AuxPacketCodec::decodeReply(0x00, false) == AuxStatus::Ok);
    assert(AuxPacketCodec::decodeReply(0x10, false) == AuxStatus::Nack);
    assert(AuxPacketCodec::decodeReply(0x20, false) == AuxStatus::Defer);
    std::printf("[PASS] 1. Native AUX ACK/NACK/DEFER\n");

    // 2. I2C-over-AUX ACK / NACK / DEFER (bits [7:6])
    assert(AuxPacketCodec::decodeReply(0x00, true) == AuxStatus::Ok);
    assert(AuxPacketCodec::decodeReply(0x40, true) == AuxStatus::Nack);
    assert(AuxPacketCodec::decodeReply(0x80, true) == AuxStatus::Defer);
    std::printf("[PASS] 2. I2C-over-AUX ACK/NACK/DEFER\n");

    // 3. MOT flag & I2C EDID chunk read (16 bytes -> 4-byte header, len-1 = 15)
    {
        auto req = I2cOverAux::buildEdidChunkRead(16, true);
        uint32_t words[5] {};
        size_t bytes = AuxPacketCodec::pack(req, words);
        assert(bytes == 4);
        uint8_t raw[20] {};
        AuxPacketCodec::unpack(words, bytes, raw);
        // cmd = I2cRead(1) | MOT(4) = 0x5 -> upper nibble 0x50
        assert(raw[0] == 0x50 && raw[1] == 0x00 && raw[2] == 0x50 && raw[3] == 15);
        std::printf("[PASS] 3. MOT flag and I2C 16-byte read header\n");
    }

    // 4. Zero-length STOP (3-byte header, MOT=0)
    {
        auto req = I2cOverAux::buildZeroLengthStop();
        uint32_t words[5] {};
        size_t bytes = AuxPacketCodec::pack(req, words);
        assert(bytes == 3);
        uint8_t raw[20] {};
        AuxPacketCodec::unpack(words, bytes, raw);
        assert(raw[0] == 0x00 && raw[1] == 0x00 && raw[2] == 0x50);
        std::printf("[PASS] 4. Zero-length I2C STOP (3-byte header)\n");
    }

    // 5. Max payload write (16 bytes -> 20-byte packet)
    {
        uint8_t payload[16];
        for (size_t i = 0; i < 16; ++i) payload[i] = static_cast<uint8_t>(0xA0 + i);
        AuxRequest req {};
        req.cmd = static_cast<uint8_t>(AuxCmd::NativeWrite);
        req.address = 0x00100;
        req.txData = payload;
        req.txSize = 16;
        uint32_t words[5] {};
        size_t bytes = AuxPacketCodec::pack(req, words);
        assert(bytes == 20);
        uint8_t out[20] {};
        AuxPacketCodec::unpack(words, 20, out);
        assert(out[0] == 0x80 && out[1] == 0x01 && out[2] == 0x00 && out[3] == 15);
        assert(std::memcmp(out + 4, payload, 16) == 0);
        std::printf("[PASS] 5. Max 16-byte payload pack/unpack\n");
    }

    // 6. Malformed reply (reserved 0x3 or non-zero low nibble)
    assert(AuxPacketCodec::decodeReply(0x30, false) == AuxStatus::MalformedReply);
    assert(AuxPacketCodec::decodeReply(0xC0, true)  == AuxStatus::MalformedReply);
    assert(AuxPacketCodec::decodeReply(0x01, false) == AuxStatus::MalformedReply);
    std::printf("[PASS] 6. Malformed reply codes rejected\n");

    // 7. Empty / truncated unpack & invalid pack
    {
        uint32_t words[5] {};
        AuxPacketCodec::unpack(words, 0, nullptr);
        AuxRequest bad {};
        bad.cmd = static_cast<uint8_t>(AuxCmd::NativeRead);
        bad.rxSize = 0;
        assert(AuxPacketCodec::pack(bad, words) == 0);
        std::printf("[PASS] 7. Empty / invalid pack & unpack handled\n");
    }

    // 8. Timeout vs Receive Error vs Busy vs Done in DDI_AUX_CTL_A
    {
        size_t rxCnt = 0;
        assert(AuxPacketCodec::decodeCtlStatus(Regs::kDpAuxCtlSendBusy, rxCnt) == AuxStatus::Busy);
        assert(AuxPacketCodec::decodeCtlStatus(Regs::kDpAuxCtlTimeoutError, rxCnt) == AuxStatus::Timeout);
        assert(AuxPacketCodec::decodeCtlStatus(Regs::kDpAuxCtlReceiveError, rxCnt) == AuxStatus::ReceiveError);
        assert(AuxPacketCodec::decodeCtlStatus(Regs::kDpAuxCtlDone | (17U << Regs::kDpAuxCtlMsgSizeShift), rxCnt) == AuxStatus::Ok);
        assert(rxCnt == 17);
        std::printf("[PASS] 8. Timeout, ReceiveError, Busy, Done decoded distinctly\n");
    }

    // 9. Hardware transport remains disabled
    {
        IntelXeAUX aux;
        AuxReply reply {};
        auto req = I2cOverAux::buildEdidChunkRead(16, true);
        assert(aux.performTransaction(req, reply) == AuxStatus::Disabled);
        assert(reply.status == AuxStatus::Disabled);
        std::printf("[PASS] 9. Hardware AUX transport remains disabled\n");
    }

    std::printf("All 9 AUX protocol tests passed.\n");
    return 0;
}
