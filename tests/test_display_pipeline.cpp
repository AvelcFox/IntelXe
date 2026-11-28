#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "IntelXeFramebuffer/IntelXeDisplayTopology.hpp"
#include "IntelXeFramebuffer/IntelXeDPCD.hpp"
#include "IntelXeFramebuffer/IntelXePHY.hpp"
#include "IntelXeFramebuffer/IntelXeDisplayPipeline.hpp"

using namespace IntelXe;

namespace {

class MockDpAux final : public IAuxTransport {
public:
    uint8_t dpcd[16] {
        0x14, // DPCD rev 1.4
        0x0A, // HBR (2.7 Gbps)
        0x82, // 2 lanes + Enhanced Framing
        0x00, // Downspread
        0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x00,
        0x01, // ASSR supported
        0x00, 0x00
    };
    uint8_t lastLinkBw          = 0;
    uint8_t lastLaneCount       = 0;
    uint8_t lastTrainingPattern = 0xFF;
    uint8_t lastLaneSet[4] {};
    uint32_t crReads            = 0;
    uint32_t eqReads            = 0;
    bool     failCr             = false;
    bool     injectDeferOnce    = true;

    AuxStatus performTransaction(const AuxRequest &req, AuxReply &outReply) override {
        outReply = {};
        if (injectDeferOnce) {
            injectDeferOnce = false;
            outReply.status = AuxStatus::Defer;
            return AuxStatus::Defer;
        }

        if (req.cmd == static_cast<uint8_t>(AuxCmd::NativeRead)) {
            if (req.address == DpcdReg::kDpcdRev && req.rxSize == 16) {
                memcpy(outReply.rxData, dpcd, 16);
                outReply.rxSize = 16;
                outReply.status = AuxStatus::Ok;
                return AuxStatus::Ok;
            }
            if (req.address == DpcdReg::kLane01Status && req.rxSize == 3) {
                if ((lastTrainingPattern & 0x03U) == DpcdReg::kTrainingPattern1) {
                    ++crReads;
                    if (!failCr && crReads >= 2) {
                        outReply.rxData[0] = 0x11; // Lane 0 & 1 CR_DONE
                    } else {
                        outReply.rxData[0] = 0x00;
                    }
                    outReply.rxData[1] = 0x00;
                    outReply.rxData[2] = 0x00;
                } else {
                    ++eqReads;
                    if (eqReads >= 2) {
                        outReply.rxData[0] = 0x77; // CR + EQ + SYM_LOCKED on lanes 0 & 1
                        outReply.rxData[2] = 0x01; // INTERLANE_ALIGN_DONE
                    } else {
                        outReply.rxData[0] = 0x11;
                        outReply.rxData[2] = 0x00;
                    }
                    outReply.rxData[1] = 0x00;
                }
                outReply.rxSize = 3;
                outReply.status = AuxStatus::Ok;
                return AuxStatus::Ok;
            }
            if (req.address == DpcdReg::kAdjustRequestLane01 && req.rxSize == 2) {
                // Request swing=1, pre-emph=1 on lanes 0 & 1
                outReply.rxData[0] = 0x55;
                outReply.rxData[1] = 0x00;
                outReply.rxSize    = 2;
                outReply.status    = AuxStatus::Ok;
                return AuxStatus::Ok;
            }
        } else if (req.cmd == static_cast<uint8_t>(AuxCmd::NativeWrite)) {
            if (req.address == DpcdReg::kLinkBwSet && req.txSize >= 2 && req.txData) {
                lastLinkBw    = req.txData[0];
                lastLaneCount = req.txData[1];
                outReply.status = AuxStatus::Ok;
                return AuxStatus::Ok;
            }
            if (req.address == DpcdReg::kTrainingPatternSet && req.txSize >= 1 && req.txData) {
                lastTrainingPattern = req.txData[0];
                outReply.status     = AuxStatus::Ok;
                return AuxStatus::Ok;
            }
            if (req.address == DpcdReg::kTrainingLane0Set && req.txSize <= 4 && req.txData) {
                for (size_t i = 0; i < req.txSize; ++i) {
                    lastLaneSet[i] = req.txData[i];
                }
                outReply.status = AuxStatus::Ok;
                return AuxStatus::Ok;
            }
        }
        outReply.status = AuxStatus::Nack;
        return AuxStatus::Nack;
    }
};

DisplayEngineSnapshot makeValidDeSnapshot() {
    DisplayEngineSnapshot de {};
    de.integrity                  = SnapshotIntegrity::Valid;
    de.transcoderEnabled          = {true, ParamStatus::Ok};
    de.planeEnabled               = {true, ParamStatus::Ok};
    de.ddiEnabled                 = {true, ParamStatus::Ok};
    de.displayMode                = {DisplayModeKind::DpSst, ParamStatus::Ok};
    de.planeWidth                 = {1920U, ParamStatus::Ok};
    de.planeHeight                = {1080U, ParamStatus::Ok};
    de.planeStride                = {120U, ParamStatus::Ok};
    de.pixelFormat                = {PixelFormatKind::XRGB8888, ParamStatus::Ok};
    de.tilingMode                 = {TilingMode::Linear, ParamStatus::Ok};
    de.surfaceAddress             = {0U, ParamStatus::Suspicious};
    return de;
}

DisplayHardwareSnapshot makeValidHwSnapshot() {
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

static void testTopology() {
    IntelXeDisplayTopology topo {};
    const auto de = makeValidDeSnapshot();
    const auto hw = makeValidHwSnapshot();
    assert(topo.ingestReadOnlySnapshots(de, hw));
    assert(topo.hasPowerAndClockPrereqs());
    assert(topo.panelPowerOn());
    assert(topo.cdclkKhz() == 324000U);

    // Tiger Lake Gen12: eDP on DdiA cannot bind to TranscoderB
    assert(!topo.bindEdpPath(PipeId::PipeA, TranscoderId::TranscoderB, DdiId::DdiA, DpllId::Dpll0));
    assert(topo.bindEdpPath(PipeId::PipeA, TranscoderId::TranscoderA, DdiId::DdiA, DpllId::Dpll0));

    assert(topo.ddi(DdiId::DdiA)->phy == PhyId::PhyA);
    assert(topo.ddi(DdiId::DdiB)->phy == PhyId::PhyB);
    assert(IntelXeDisplayTopology::checkCdclkSufficient(148500U, 324000U));
    assert(!IntelXeDisplayTopology::checkCdclkSufficient(400000U, 324000U));

    assert(topo.configureCursorPlane(PipeId::PipeA, 64U, 64U, 0x10000ULL));
    assert(!topo.configureCursorPlane(PipeId::PipeA, 50U, 50U, 0x10000ULL));

    printf("[PASS] 1. Stage A DisplayTopology (TGL-U bindings, CDCLK & Cursor constraints)\n");
}

static void testDpcdAndLinkTraining() {
    MockDpAux aux {};
    DpcdCapabilities caps {};
    assert(IntelXeDPCD::readCapabilities(aux, caps) == AuxStatus::Ok);
    assert(caps.valid && caps.dpcdRev == 0x14);
    assert(caps.maxLinkRate == DpLinkRate::Hbr && caps.maxLaneCount == 2);
    assert(caps.enhancedFraming && caps.assrSupported);

    LinkTrainingConfig cfg {};
    cfg.linkRate        = DpLinkRate::Hbr;
    cfg.laneCount       = 2;
    cfg.enhancedFraming = true;
    assert(IntelXeLinkTraining::validateConfig(cfg, caps));

    LinkTrainingResult lt = IntelXeLinkTraining::run(aux, cfg);
    assert(lt.state == LinkTrainingState::Trained);
    assert(lt.crPassed && lt.eqPassed);
    assert(lt.crIterations == 2 && lt.eqIterations == 2);
    assert(lt.finalSwing[0] == 1 && lt.finalPreEmph[0] == 1);
    assert(aux.lastTrainingPattern == DpcdReg::kTrainingPatternDisable);

    // CR failure must clear DP_TRAINING_PATTERN_SET = 0
    MockDpAux failAux {};
    failAux.failCr = true;
    failAux.injectDeferOnce = false;
    LinkTrainingResult failLt = IntelXeLinkTraining::run(failAux, cfg);
    assert(failLt.state == LinkTrainingState::Failed);
    assert(!failLt.crPassed);
    assert(failAux.lastTrainingPattern == DpcdReg::kTrainingPatternDisable);

    // Hardware AUX transport remains disabled
    IntelXeAUX hwAux {};
    DpcdCapabilities unused {};
    assert(IntelXeDPCD::readCapabilities(hwAux, unused) == AuxStatus::Disabled);

    printf("[PASS] 2. Stage B DPCD & LinkTraining (CR/EQ, DEFER retry, recovery & disabled HW AUX)\n");
}

static void testPhyModel() {
    IntelXePHY phy {};
    const auto hw = makeValidHwSnapshot();
    assert(!phy.isHardwareMutationEnabled());

    PhyChannelConfig badCfg {};
    badCfg.phy          = PhyId::PhyB; // Mismatch with DdiA
    badCfg.ddi          = DdiId::DdiA;
    badCfg.dpll         = DpllId::Dpll0;
    badCfg.linkRate     = DpLinkRate::Hbr;
    badCfg.laneCount    = 2;
    assert(!phy.prepareChannel(hw, badCfg));

    PhyChannelConfig invalidSwing = badCfg;
    invalidSwing.phy          = PhyId::PhyA;
    invalidSwing.voltageSwing = 3;
    invalidSwing.preEmphasis  = 1; // 3 + 1 > 3 invalid
    assert(!phy.prepareChannel(hw, invalidSwing));

    PhyChannelConfig goodCfg = badCfg;
    goodCfg.phy = PhyId::PhyA;
    assert(phy.prepareChannel(hw, goodCfg));
    assert(phy.state().prereqsValid && phy.state().prepared && !phy.state().hardwareWritten);

    printf("[PASS] 3. Stage C Combo PHY prerequisites, swing/pre-emph & no-MMIO-write invariant\n");
}

static void testDisplayPipelineOrchestration() {
    MockGgttBackend mockGgtt {};
    IntelXeGGTT ggtt {};
    assert(ggtt.initialize(64ULL * 1024ULL * 1024ULL, kGgttPageSize,
                           32ULL * 1024ULL * 1024ULL, &mockGgtt));
    IntelXeMemoryManager mm {};
    assert(mm.initialize(64ULL * 1024ULL * 1024ULL, &ggtt));
    IntelXeSurfaceManager sm {};
    assert(sm.initialize(&mm));

    MockDpAux aux {};
    IntelXeDisplayPipeline pipeline {};
    assert(pipeline.attachSubsystems(&sm, &aux));

    const auto de = makeValidDeSnapshot();
    const auto hw = makeValidHwSnapshot();
    DisplayPipelineConfig cfg {};

    // Happy path (mocked GGTT + mock AUX)
    assert(pipeline.prepare(de, hw, cfg));
    assert(pipeline.status().stage == DisplayPipelineStage::PipelineReady);
    assert(pipeline.status().scanoutCheck.eligible);
    assert(pipeline.status().scanoutCheck.planeStrideReg == 120U);
    assert(pipeline.status().linkResult.state == LinkTrainingState::Trained);
    assert(sm.activeSurfaceCount() == 1);
    assert(ggtt.activeAllocationCount() == 1);

    // Explicit rollback cleans up surface, GGTT & memory
    pipeline.rollback();
    assert(sm.activeSurfaceCount() == 0);
    assert(ggtt.activeAllocationCount() == 0);
    assert(mm.allocatedBytes() == 0);

    // Failure at AUX stage (hardware AUX disabled) triggers automatic rollback
    IntelXeAUX hwAux {};
    assert(pipeline.attachSubsystems(&sm, &hwAux));
    assert(!pipeline.prepare(de, hw, cfg));
    assert(pipeline.status().rolledBack);
    assert(sm.activeSurfaceCount() == 0);
    assert(ggtt.activeAllocationCount() == 0);
    assert(mm.allocatedBytes() == 0);

    // Failure at GGTT stage (hardware GGTT read-only) triggers automatic rollback
    IntelXeHardwareGgttBackend hwGgtt {};
    IntelXeGGTT roGgtt {};
    assert(roGgtt.initialize(64ULL * 1024ULL * 1024ULL, kGgttPageSize,
                             32ULL * 1024ULL * 1024ULL, &hwGgtt));
    IntelXeMemoryManager roMm {};
    assert(roMm.initialize(64ULL * 1024ULL * 1024ULL, &roGgtt));
    IntelXeSurfaceManager roSm {};
    assert(roSm.initialize(&roMm));
    assert(pipeline.attachSubsystems(&roSm, &aux));
    assert(!pipeline.prepare(de, hw, cfg));
    assert(pipeline.status().rolledBack);
    assert(roSm.activeSurfaceCount() == 0);
    assert(roMm.allocatedBytes() == 0);

    printf("[PASS] 4. Stage D DisplayPipeline end-to-end & deterministic rollback on failure\n");
}

int main() {
    testTopology();
    testDpcdAndLinkTraining();
    testPhyModel();
    testDisplayPipelineOrchestration();
    printf("All Display Engine, DPCD/LinkTraining, PHY & Pipeline tests passed.\n");
    return 0;
}
