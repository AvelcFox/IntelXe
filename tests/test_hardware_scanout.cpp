#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "IntelXeFramebuffer/IntelXeMMIO.hpp"
#include "IntelXeFramebuffer/IntelXeAUX.hpp"
#include "IntelXeFramebuffer/IntelXeRegisters.hpp"
#include "IntelXeFramebuffer/IntelXeDisplayPipeline.hpp"

using namespace IntelXe;

namespace {

class MockMmioAccessor final : public IMmioAccessor {
public:
    bool writable          = true;
    uint32_t failWriteReg  = 0xFFFFFFFFU;
    bool stickAuxBusy      = false;
    bool injectAuxTimeout  = false;
    bool injectAuxRxErr    = false;
    bool dropPlaneEnable   = false;
    uint8_t auxReplyCode   = 0x00U; // 0x00=ACK, 0x10=NACK, 0x20=DEFER

    uint32_t pipeSrcSz     = 0;
    uint32_t planeStride   = 0;
    uint32_t planeSize     = 0;
    uint32_t planeCtl      = 0;
    uint32_t planeSurf     = 0;
    uint32_t transDdiFunc  = 0;
    uint32_t transConf     = 0;
    uint32_t ddiBufCtl     = 0;
    uint32_t auxCtl        = 0;
    uint32_t auxData[5] {};
    uint32_t auxTxCount    = 0;

    bool isWritable() const override { return writable; }

    bool read32(uint32_t offset, uint32_t &outValue) const override {
        switch (offset) {
            case Regs::kPipeSrcSzA:        outValue = pipeSrcSz; return true;
            case Regs::kPlaneStrideA:      outValue = planeStride; return true;
            case Regs::kPlaneSizeA:        outValue = planeSize; return true;
            case Regs::kPlaneCtlA:         outValue = dropPlaneEnable ? 0U : planeCtl; return true;
            case Regs::kPlaneSurfA:        outValue = planeSurf; return true;
            case Regs::kTransDdiFuncCtlA:  outValue = transDdiFunc; return true;
            case Regs::kTransConfA:        outValue = transConf; return true;
            case Regs::kDdiBufCtlA:        outValue = ddiBufCtl; return true;
            case Regs::kDdiAuxCtlA:        outValue = auxCtl; return true;
            case Regs::kDdiAuxDataA0:      outValue = auxData[0]; return true;
            case 0x64018U:                 outValue = auxData[1]; return true;
            case 0x6401CU:                 outValue = auxData[2]; return true;
            case 0x64020U:                 outValue = auxData[3]; return true;
            case Regs::kDdiAuxDataA4:      outValue = auxData[4]; return true;
            default:                       outValue = 0; return false;
        }
    }

    bool write32(uint32_t offset, uint32_t value) override {
        if (!writable || offset == failWriteReg) {
            return false;
        }
        switch (offset) {
            case Regs::kPipeSrcSzA:        pipeSrcSz = value; return true;
            case Regs::kPlaneStrideA:      planeStride = value; return true;
            case Regs::kPlaneSizeA:        planeSize = value; return true;
            case Regs::kPlaneCtlA:         planeCtl = value; return true;
            case Regs::kPlaneSurfA:        planeSurf = value; return true;
            case Regs::kTransDdiFuncCtlA:  transDdiFunc = value; return true;
            case Regs::kTransConfA:        transConf = value; return true;
            case Regs::kDdiBufCtlA:        ddiBufCtl = value; return true;
            case Regs::kDdiAuxDataA0:      auxData[0] = value; return true;
            case 0x64018U:                 auxData[1] = value; return true;
            case 0x6401CU:                 auxData[2] = value; return true;
            case 0x64020U:                 auxData[3] = value; return true;
            case Regs::kDdiAuxDataA4:      auxData[4] = value; return true;
            case Regs::kDdiAuxCtlA:
                if (value & Regs::kDpAuxCtlSendBusy) {
                    ++auxTxCount;
                    if (stickAuxBusy) {
                        auxCtl = Regs::kDpAuxCtlSendBusy;
                    } else if (injectAuxTimeout) {
                        auxCtl = Regs::kDpAuxCtlTimeoutError;
                    } else if (injectAuxRxErr) {
                        auxCtl = Regs::kDpAuxCtlReceiveError;
                    } else {
                        // Simulate reply: 1-byte ACK/NACK/DEFER or 17-byte DPCD reply
                        const uint8_t reqCmd = static_cast<uint8_t>((auxData[0] >> 28) & 0x0FU);
                        const uint32_t addr  = (auxData[0] >> 8) & 0xFFFFFU;
                        if (auxReplyCode != 0x00U) {
                            auxData[0] = static_cast<uint32_t>(auxReplyCode) << 24;
                            auxCtl     = Regs::kDpAuxCtlDone | (1U << Regs::kDpAuxCtlMsgSizeShift);
                        } else if (reqCmd == 0x09U && addr == DpcdReg::kDpcdRev) {
                            // DPCD 16-byte capability block
                            const uint8_t resp[17] = {
                                0x00, // ACK
                                0x14, 0x0A, 0x82, 0x00,
                                0x00, 0x00, 0x00, 0x00,
                                0x00, 0x00, 0x00, 0x00,
                                0x00, 0x01, 0x00, 0x00
                            };
                            packBytesToWords(resp, 17, auxData);
                            auxCtl = Regs::kDpAuxCtlDone | (17U << Regs::kDpAuxCtlMsgSizeShift);
                        } else if (reqCmd == 0x09U && addr == DpcdReg::kLane01Status) {
                            const uint8_t resp[4] = {0x00, 0x77, 0x00, 0x01};
                            packBytesToWords(resp, 4, auxData);
                            auxCtl = Regs::kDpAuxCtlDone | (4U << Regs::kDpAuxCtlMsgSizeShift);
                        } else {
                            auxData[0] = 0x00000000U; // ACK
                            auxCtl     = Regs::kDpAuxCtlDone | (1U << Regs::kDpAuxCtlMsgSizeShift);
                        }
                    }
                } else {
                    auxCtl &= ~(value & (Regs::kDpAuxCtlDone | Regs::kDpAuxCtlTimeoutError | Regs::kDpAuxCtlReceiveError));
                }
                return true;
            default:
                return false;
        }
    }

    static void packBytesToWords(const uint8_t *bytes, size_t len, uint32_t words[5]) {
        for (size_t i = 0; i < 5; ++i) {
            words[i] = 0;
        }
        for (size_t i = 0; i < len && i < 20; ++i) {
            const size_t w = i / 4;
            const size_t s = (3 - (i % 4)) * 8;
            words[w] |= static_cast<uint32_t>(bytes[i]) << s;
        }
    }
};

DisplayEngineSnapshot makeDeSnapshot() {
    DisplayEngineSnapshot de {};
    de.integrity         = SnapshotIntegrity::Valid;
    de.transcoderEnabled = {false, ParamStatus::Ok};
    de.planeEnabled      = {false, ParamStatus::Ok};
    de.ddiEnabled        = {false, ParamStatus::Ok};
    de.displayMode       = {DisplayModeKind::DpSst, ParamStatus::Ok};
    return de;
}

DisplayHardwareSnapshot makeHwSnapshot() {
    DisplayHardwareSnapshot hw {};
    hw.auxPowerWell.anyActive = true;
    hw.ddiPowerWell.anyActive = true;
    hw.pps.panelPowerOn       = true;
    hw.cdclk.status           = DiagStatus::Valid;
    hw.cdclk.freqKhz          = 324000U;
    hw.snapshotIntegrity      = DiagStatus::Valid;
    return hw;
}

} // namespace

static void testHardwareAuxWithMockMmio() {
    MockMmioAccessor mmio {};
    IntelXeAUX aux {};
    aux.attachMmio(&mmio);

    // Default disabled until both hardwareEnabled and prereqsVerified are set
    AuxRequest probe = I2cOverAux::buildZeroLengthStop();
    AuxReply reply {};
    assert(aux.performTransaction(probe, reply) == AuxStatus::Disabled);

    aux.setHardwareEnabled(true);
    assert(aux.performTransaction(probe, reply) == AuxStatus::Disabled);

    aux.setPrerequisitesVerified(true);
    assert(aux.isHardwareActive());

    // Native DPCD read via DDI_AUX_CTL_A / DDI_AUX_DATA_A
    DpcdCapabilities caps {};
    assert(IntelXeDPCD::readCapabilities(aux, caps) == AuxStatus::Ok);
    assert(caps.valid && caps.maxLinkRate == DpLinkRate::Hbr && caps.maxLaneCount == 2);

    // NACK, Timeout, ReceiveError & Sticky Busy handling
    mmio.auxReplyCode = 0x10U;
    assert(IntelXeDPCD::readCapabilities(aux, caps) == AuxStatus::Nack);

    mmio.auxReplyCode = 0x00U;
    mmio.injectAuxTimeout = true;
    assert(IntelXeDPCD::readCapabilities(aux, caps) == AuxStatus::Timeout);

    mmio.injectAuxTimeout = false;
    mmio.injectAuxRxErr   = true;
    assert(IntelXeDPCD::readCapabilities(aux, caps) == AuxStatus::ReceiveError);

    mmio.injectAuxRxErr = false;
    mmio.stickAuxBusy   = true;
    assert(IntelXeDPCD::readCapabilities(aux, caps) == AuxStatus::Timeout);

    printf("[PASS] 1. Hardware AUX (DDI_AUX_CTL_A / DATA_A, prereqs gate, NACK/Timeout/RxErr)\n");
}

static void testDiagnosticFramebufferPattern() {
    constexpr uint32_t W = 1920U;
    constexpr uint32_t H = 1080U;
    constexpr uint32_t S = 7680U;
    uint8_t *buf = static_cast<uint8_t *>(malloc(static_cast<size_t>(S) * H));
    assert(buf != nullptr);
    memset(buf, 0, static_cast<size_t>(S) * H);

    assert(IntelXeSurfaceManager::fillDiagnosticBuffer(buf, W, H, S, PixelFormatKind::XRGB8888));

    const uint32_t *px = reinterpret_cast<const uint32_t *>(buf);
    // Border pixel (0,0) = white
    assert(px[0] == 0x00FFFFFFU);
    // Top-left calibration square (10,10) = green
    assert(px[10U * W + 10U] == 0x0000FF00U);
    // Top-right calibration square (1900,10) = red
    assert(px[10U * W + 1900U] == 0x00FF0000U);
    // Center crosshair (960,540) = yellow
    assert(px[540U * W + 960U] == 0x00FFFF00U);

    free(buf);
    printf("[PASS] 2. Diagnostic 1920x1080 XRGB8888 framebuffer pattern & stride check\n");
}

static void testFullOptInScanoutAndRollback() {
    MockMmioAccessor mmio {};
    MockGgttBackend mockGgtt {};
    IntelXeGGTT ggtt {};
    assert(ggtt.initialize(64ULL * 1024ULL * 1024ULL, kGgttPageSize,
                           32ULL * 1024ULL * 1024ULL, &mockGgtt));

    IntelXeMemoryManager mm {};
    assert(mm.initialize(64ULL * 1024ULL * 1024ULL, &ggtt));

    IntelXeSurfaceManager sm {};
    assert(sm.initialize(&mm));

    IntelXeAUX aux {};
    aux.attachMmio(&mmio);
    aux.setHardwareEnabled(true);
    aux.setPrerequisitesVerified(true);

    IntelXeHardwareDisplayOps hwOps {};
    hwOps.attachMmio(&mmio);
    hwOps.setActivationEnabled(true);

    IntelXeDisplayPipeline pipeline {};
    assert(pipeline.attachSubsystems(&sm, &aux, &hwOps));

    const auto de = makeDeSnapshot();
    const auto hw = makeHwSnapshot();
    DisplayPipelineConfig cfg {};
    cfg.optInHwActivation = true;

    // 1. Happy path -> DisplayActive with verified register programming
    assert(pipeline.executeScanoutPipeline(de, hw, cfg));
    assert(pipeline.status().stage == DisplayPipelineStage::DisplayActive);
    assert(pipeline.status().displayActive);
    assert(mmio.pipeSrcSz == (((1920U - 1U) << 16) | (1080U - 1U)));
    assert(mmio.planeStride == 120U);
    assert(mmio.planeSize == (((1080U - 1U) << 16) | (1920U - 1U)));
    assert((mmio.planeCtl & Regs::kPlaneCtlEnable) != 0U);
    assert((mmio.planeCtl & Regs::kPlaneCtlFormatXrgb8888) != 0U);
    assert(mmio.planeSurf == pipeline.status().scanoutCheck.planeSurfReg);
    assert((mmio.transConf & Regs::kTransConfEnable) != 0U);
    assert((mmio.ddiBufCtl & Regs::kDdiBufCtlEnable) != 0U);

    pipeline.logDiagnostics(de, hw);
    pipeline.rollback();
    assert(mmio.planeCtl == 0U && mmio.transConf == 0U && mmio.ddiBufCtl == 0U);
    assert(sm.activeSurfaceCount() == 0 && ggtt.activeAllocationCount() == 0);

    // 2. Inject write failure at PLANE_SURF_A -> Recovering -> Failed + rollback
    // Also verify firmware-enabled TRANS_CONF_A / DDI_BUF_CTL_A are NOT clobbered!
    mmio.transConf = Regs::kTransConfEnable;
    mmio.ddiBufCtl = Regs::kDdiBufCtlEnable;
    mmio.failWriteReg = Regs::kPlaneSurfA;
    assert(!pipeline.executeScanoutPipeline(de, hw, cfg));
    assert(pipeline.status().stage == DisplayPipelineStage::Failed);
    assert(!pipeline.status().displayActive);
    assert(pipeline.status().rolledBack);
    assert(pipeline.isFaultLatched());
    assert(mmio.planeCtl == 0U);
    assert(mmio.transConf == Regs::kTransConfEnable);
    assert(mmio.ddiBufCtl == Regs::kDdiBufCtlEnable);
    assert(sm.activeSurfaceCount() == 0 && mm.allocatedBytes() == 0);

    // Fault latch prevents infinite retry until explicit resetFaultLatch()
    mmio.failWriteReg = 0xFFFFFFFFU;
    assert(!pipeline.executeScanoutPipeline(de, hw, cfg));
    assert(pipeline.isFaultLatched());
    pipeline.resetFaultLatch();

    // 3. Inject verification failure (PLANE_CTL enable didn't stick) -> never DisplayActive
    mmio.dropPlaneEnable = true;
    assert(!pipeline.executeScanoutPipeline(de, hw, cfg));
    assert(!pipeline.status().displayActive);
    assert(pipeline.status().rolledBack);
    assert(mmio.planeCtl == 0U);

    // 4. Partial GGTT PTE write failure rolls back previously written PTEs
    class PartialFailGgtt final : public IGgttBackend {
    public:
        uint64_t ptes[8] {};
        bool isWritable() const override { return true; }
        bool writePte(uint32_t entryIndex, uint64_t pteValue) override {
            if (entryIndex == 3 && pteValue != 0) {
                return false; // Fail on 3rd page
            }
            if (entryIndex < 8) {
                ptes[entryIndex] = pteValue;
            }
            return true;
        }
        bool readPte(uint32_t entryIndex, uint64_t &outPte) const override {
            outPte = (entryIndex < 8) ? ptes[entryIndex] : 0;
            return true;
        }
        bool flushTlb() override { return true; }
    } partialGgtt;
    IntelXeGGTT pGgtt {};
    assert(pGgtt.initialize(1024ULL * 1024ULL, kGgttPageSize, 1024ULL * 1024ULL, &partialGgtt));
    GgttRange pr {};
    assert(pGgtt.allocateRange(16384, kGgttPageSize, pr));
    assert(!pGgtt.mapContiguous(pr.allocId, 0x100000000ULL, GgttCachePolicy::Uncached));
    assert(partialGgtt.ptes[1] == 0 && partialGgtt.ptes[2] == 0);

    printf("[PASS] 3. Stage E Opt-In Scanout Activation, Failure Injection & Rollback\n");
}

int main() {
    testHardwareAuxWithMockMmio();
    testDiagnosticFramebufferPattern();
    testFullOptInScanoutAndRollback();
    printf("All Stage E Hardware Scanout & Mock MMIO tests passed.\n");
    return 0;
}
