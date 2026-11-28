#include "../IntelXeFramebuffer/IntelXeDisplayEngine.hpp"
#include "../IntelXeFramebuffer/IntelXeFramebufferMemory.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <array>

using namespace IntelXe;

namespace {

class MockAuxTransport final : public IAuxTransport {
public:
    AuxStatus nextStatus = AuxStatus::Ok;
    uint32_t  deferCount = 0;
    uint32_t  calls      = 0;
    uint8_t   edidData[kEdidBlockSize] {};

    AuxStatus performTransaction(const AuxRequest &req, AuxReply &outReply) override {
        calls++;
        outReply = {};
        if (deferCount > 0) {
            deferCount--;
            outReply.status = AuxStatus::Defer;
            return AuxStatus::Defer;
        }
        if (nextStatus != AuxStatus::Ok) {
            outReply.status = nextStatus;
            return nextStatus;
        }
        if (req.cmd == static_cast<uint8_t>(AuxCmd::I2cRead)) {
            const size_t n = (req.rxSize <= kDpAuxMaxPayloadBytes) ? req.rxSize : kDpAuxMaxPayloadBytes;
            std::memcpy(outReply.rxData, edidData + rxOffset, n);
            outReply.rxSize = n;
            rxOffset += n;
        }
        outReply.status = AuxStatus::Ok;
        return AuxStatus::Ok;
    }

    size_t rxOffset = 0;
};

void buildEdid1920x1080(uint8_t out[256]) {
    std::memset(out, 0, 256);
    const uint8_t hdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    std::memcpy(out, hdr, 8);
    out[8] = 0x06; out[9] = 0xAF; // AUO
    out[18] = 1; out[19] = 4;     // EDID 1.4
    out[126] = 1;                 // 1 extension block

    // DTD #0: 1920x1080 @ 138.7 MHz
    uint8_t *dtd = out + 0x36;
    dtd[0] = 0x2E; dtd[1] = 0x36; // 13870 * 10kHz
    dtd[2] = 0x80; dtd[3] = 0xA0; dtd[4] = 0x70; // 1920 + 160
    dtd[5] = 0x38; dtd[6] = 0x1F; dtd[7] = 0x40; // 1080 + 31

    uint32_t sum0 = 0;
    for (size_t i = 0; i < 127; ++i) sum0 += out[i];
    out[127] = static_cast<uint8_t>((256U - (sum0 & 0xFFU)) & 0xFFU);

    // Extension block 1: CEA-861 (tag 0x02) with DTD at offset 4 (1280x720)
    uint8_t *ext = out + 128;
    ext[0] = 0x02; ext[1] = 0x03; ext[2] = 4;
    uint8_t *edtd = ext + 4;
    edtd[0] = 0x01; edtd[1] = 0x1D; // 7425 * 10kHz
    edtd[2] = 0x00; edtd[3] = 0x72; edtd[4] = 0x51; // 1280 + 370
    edtd[5] = 0xD0; edtd[6] = 0x1E; edtd[7] = 0x20; // 720 + 30

    uint32_t sum1 = 0;
    for (size_t i = 0; i < 127; ++i) sum1 += ext[i];
    ext[127] = static_cast<uint8_t>((256U - (sum1 & 0xFFU)) & 0xFFU);
}

} // namespace

int main() {
    uint8_t edid256[256] {};
    buildEdid1920x1080(edid256);

    // 1. EDID full parse (base + CEA-861 extension) & refresh rate
    {
        EdidInfo info {};
        assert(IntelXeEDID::parseFull(edid256, sizeof(edid256), info));
        assert(info.valid && info.validExtBlocks == 1 && info.timingCount == 2);
        assert(info.timings[0].hActive == 1920 && info.timings[0].vActive == 1080);
        assert(info.timings[1].hActive == 1280 && info.timings[1].vActive == 720);
        const uint32_t hz16 = IntelXeEDID::computeRefreshHz16_16(info.timings[0]);
        assert((hz16 >> 16) >= 59 && (hz16 >> 16) <= 61);
        std::printf("[PASS] 1. Full EDID (base + CEA-861 extension, 2 modes)\n");
    }

    // 2. DisplayModeTable & 64-byte Gen12 stride alignment
    {
        uint32_t stride = 0;
        assert(DisplayModeTable::computeAlignedStride(1920, 4, 64, stride));
        assert(stride == 7680);
        assert(DisplayModeTable::computeAlignedStride(1366, 4, 64, stride));
        assert(stride == 5504 && (stride % 64) == 0); // 1366*4=5464 -> aligned to 5504
        assert(!DisplayModeTable::computeAlignedStride(0, 4, 64, stride));
        std::printf("[PASS] 2. DisplayModeTable 64-byte stride alignment\n");
    }

    // 3. FramebufferMemory layout & overflow bounds
    {
        FramebufferLayout lay {};
        assert(IntelXeFramebufferMemory::computeLayout(1920, 1080, 4, 64, lay));
        assert(lay.valid && lay.bytesPerRow == 7680);
        assert(lay.totalBytes == 8294400ULL); // 7680*1080 = 8294400 (exact 4KB multiple: 2025*4096)
        assert(!IntelXeFramebufferMemory::computeLayout(0, 1080, 4, 64, lay));
        assert(!IntelXeFramebufferMemory::computeLayout(16384, 16384, 4, 64, lay)); // > 256 MB cap
        std::printf("[PASS] 3. FramebufferMemory layout & overflow/cap guards\n");
    }

    // 4. DisplayEngine state machine & fallback from probed snapshot
    {
        IntelXeDisplayEngine eng;
        assert(eng.state() == PipelineState::Uninitialized);

        DisplayEngineSnapshot de {};
        de.integrity = SnapshotIntegrity::Unavailable;
        DisplayHardwareSnapshot hw {};
        assert(!eng.ingestSnapshots(de, hw));
        assert(eng.state() == PipelineState::Error);

        de.integrity = SnapshotIntegrity::Valid;
        de.planeWidth  = { 1920, ParamStatus::Ok };
        de.planeHeight = { 1080, ParamStatus::Ok };
        assert(eng.ingestSnapshots(de, hw));
        assert(eng.state() == PipelineState::HardwareProbed);
        assert(eng.configureFromProbedSnapshot());
        assert(eng.state() == PipelineState::ModeConfigured);
        assert(eng.activeMode() && eng.activeMode()->width == 1920 && eng.activeMode()->height == 1080);
        std::printf("[PASS] 4. DisplayEngine state machine & snapshot fallback\n");
    }

    // 5. eDP EDID over AUX (Mock Ok + DEFER retry + NACK + Disabled)
    {
        MockAuxTransport mock;
        std::memcpy(mock.edidData, edid256, kEdidBlockSize);
        mock.deferCount = 3; // 3 DEFERs before ACK

        uint8_t outBlock[kEdidBlockSize] {};
        assert(IntelXeDisplayEngine::readEdidBlockOverAux(mock, 0, outBlock) == AuxStatus::Ok);
        assert(std::memcmp(outBlock, edid256, kEdidBlockSize) == 0);
        assert(mock.calls == 13); // 3 defers + 1 offset + 8 reads + 1 stop

        IntelXeDisplayEngine eng;
        assert(eng.configureFromEdid(outBlock, sizeof(outBlock)));
        assert(eng.modes().count() == 1 && eng.selectMode(1));

        mock.nextStatus = AuxStatus::Nack;
        assert(IntelXeDisplayEngine::readEdidBlockOverAux(mock, 0, outBlock) == AuxStatus::Nack);

        IntelXeAUX realDisabledAux;
        assert(IntelXeDisplayEngine::readEdidBlockOverAux(realDisabledAux, 0, outBlock) == AuxStatus::Disabled);
        std::printf("[PASS] 5. eDP EDID over AUX (DEFER retry, NACK, Disabled)\n");
    }

    std::printf("All Stage Framebuffer architecture tests passed.\n");
    return 0;
}
