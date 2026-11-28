#include "../IntelXeFramebuffer/IntelXeDisplayEngine.hpp"
#include "../IntelXeFramebuffer/IntelXeDisplayBackend.hpp"
#include "../IntelXeFramebuffer/IntelXeFramebufferMemory.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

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
    dtd[0] = 0x2E; dtd[1] = 0x36;
    dtd[2] = 0x80; dtd[3] = 0xA0; dtd[4] = 0x70;
    dtd[5] = 0x38; dtd[6] = 0x1F; dtd[7] = 0x40;

    uint32_t sum0 = 0;
    for (size_t i = 0; i < 127; ++i) sum0 += out[i];
    out[127] = static_cast<uint8_t>((256U - (sum0 & 0xFFU)) & 0xFFU);

    // Extension block 1: CEA-861 (1280x720)
    uint8_t *ext = out + 128;
    ext[0] = 0x02; ext[1] = 0x03; ext[2] = 4;
    uint8_t *edtd = ext + 4;
    edtd[0] = 0x01; edtd[1] = 0x1D;
    edtd[2] = 0x00; edtd[3] = 0x72; edtd[4] = 0x51;
    edtd[5] = 0xD0; edtd[6] = 0x1E; edtd[7] = 0x20;

    uint32_t sum1 = 0;
    for (size_t i = 0; i < 127; ++i) sum1 += ext[i];
    ext[127] = static_cast<uint8_t>((256U - (sum1 & 0xFFU)) & 0xFFU);
}

} // namespace

int main() {
    uint8_t edid256[256] {};
    buildEdid1920x1080(edid256);

    // 1. EDID full parse + invalid extension checksum handling
    {
        EdidInfo info {};
        assert(IntelXeEDID::parseFull(edid256, sizeof(edid256), info));
        assert(info.valid && info.validExtBlocks == 1 && info.timingCount == 2);

        uint8_t badExt[256] {};
        std::memcpy(badExt, edid256, 256);
        badExt[255] ^= 0x55; // Corrupt extension checksum only
        EdidInfo info2 {};
        assert(IntelXeEDID::parseFull(badExt, sizeof(badExt), info2));
        assert(info2.valid && info2.validExtBlocks == 0 && info2.timingCount == 1);
        std::printf("[PASS] 1. Full EDID & invalid extension checksum rejected\n");
    }

    // 2. DisplayModeTable: duplicate mode suppression & invalid modes
    {
        DisplayModeTable tbl;
        assert(tbl.addMode(1920, 1080, 60U << 16, true, true));
        assert(tbl.addMode(1920, 1080, 60U << 16, true, true)); // Duplicate
        assert(tbl.count() == 1);
        assert(!tbl.addMode(0, 1080, 60U << 16, false, false));
        assert(!tbl.addMode(20000, 1080, 60U << 16, false, false));
        assert(tbl.findById(999) == nullptr);
        std::printf("[PASS] 2. DisplayModeTable duplicate suppression & bounds\n");
    }

    // 3. FramebufferMemory layout, alignment, overflow & cap
    {
        FramebufferLayout lay {};
        assert(IntelXeFramebufferMemory::computeLayout(1920, 1080, 4, 64, lay));
        assert(lay.valid && lay.bytesPerRow == 7680);
        assert((lay.totalBytes % kPageAlignBytes) == 0);
        assert(!IntelXeFramebufferMemory::computeLayout(0, 1080, 4, 64, lay));
        assert(!IntelXeFramebufferMemory::computeLayout(16384, 16384, 4, 64, lay));
        std::printf("[PASS] 3. FramebufferMemory alignment, overflow & cap guards\n");
    }

    // 4. SoftwareDisplayBackend: normal mode, alloc failure, partial init & shutdown
    {
        SoftwareDisplayBackend sw;
        assert(sw.kind() == DisplayBackendKind::Software);
        assert(!sw.supportsHardwareScanout());

        DisplayModeDesc m {};
        m.modeId = 1; m.width = 1920; m.height = 1080;
        // Before initialize() -> must fail
        assert(!sw.configureMode(m));

        DisplayEngineSnapshot de {};
        de.integrity = SnapshotIntegrity::Valid;
        DisplayHardwareSnapshot hw {};
        assert(sw.initialize(de, hw));
        assert(sw.configureMode(m));
        assert(sw.simulatedLayout().valid && sw.simulatedLayout().bytesPerRow == 7680);

        // Simulated allocation failure
        sw.setSimulateAllocFailure(true);
        assert(!sw.configureMode(m));
        sw.setSimulateAllocFailure(false);

        uint8_t dummy[kEdidBlockSize] {};
        assert(sw.readEdidBlock(0, dummy) == AuxStatus::Disabled);

        sw.shutdown();
        assert(!sw.isInitialized());
        std::printf("[PASS] 4. SoftwareDisplayBackend lifecycle & alloc-failure recovery\n");
    }

    // 5. IntelXeHardwareDisplayBackend: safely disabled for mutations
    {
        IntelXeHardwareDisplayBackend hwBackend;
        assert(hwBackend.kind() == DisplayBackendKind::Hardware);
        assert(!hwBackend.supportsHardwareScanout());

        DisplayEngineSnapshot de {};
        de.integrity = SnapshotIntegrity::Valid;
        DisplayHardwareSnapshot hw {};
        hw.auxPowerWell.anyActive = true;
        hw.ddiPowerWell.anyActive = true;
        hw.pps.panelPowerOn       = true;

        assert(hwBackend.initialize(de, hw));
        assert(hwBackend.hasValidPrerequisites());

        DisplayModeDesc m {};
        m.width = 1920; m.height = 1080;
        assert(!hwBackend.configureMode(m)); // Hardware modeset disabled

        uint8_t dummy[kEdidBlockSize] {};
        assert(hwBackend.readEdidBlock(0, dummy) == AuxStatus::Disabled);
        hwBackend.shutdown();
        assert(!hwBackend.hasValidPrerequisites());
        std::printf("[PASS] 5. IntelXeHardwareDisplayBackend read-only & disabled mutations\n");
    }

    // 6. DisplayEngine state machine & eDP AUX retry/error handling
    {
        IntelXeDisplayEngine eng;
        assert(eng.state() == PipelineState::Uninitialized);
        assert(!eng.selectMode(1));

        MockAuxTransport mock;
        std::memcpy(mock.edidData, edid256, kEdidBlockSize);
        mock.deferCount = 2;
        uint8_t outBlock[kEdidBlockSize] {};
        assert(IntelXeDisplayEngine::readEdidBlockOverAux(mock, 0, outBlock) == AuxStatus::Ok);
        assert(eng.configureFromEdid(outBlock, sizeof(outBlock)));
        assert(eng.state() == PipelineState::ModeConfigured);

        mock.nextStatus = AuxStatus::Timeout;
        assert(IntelXeDisplayEngine::readEdidBlockOverAux(mock, 0, outBlock) == AuxStatus::Timeout);
        std::printf("[PASS] 6. DisplayEngine state machine & AUX retry/timeout\n");
    }

    std::printf("All Stage ABI Hardening & DisplayBackend tests passed.\n");
    return 0;
}
