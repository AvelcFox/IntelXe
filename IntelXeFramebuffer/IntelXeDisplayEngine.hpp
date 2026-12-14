#pragma once

#include <stdint.h>
#include <stddef.h>
#include "IntelXeAUX.hpp"
#include "IntelXeEDID.hpp"
#include "IntelXeDisplayMode.hpp"
#include "IntelXeMMIO.hpp"
#include "IntelXeDisplayDiagnostics.hpp"

namespace IntelXe {

enum class PipelineState : uint8_t {
    Uninitialized = 0,
    HardwareProbed,
    EdidReady,
    ModeConfigured,
    Error
};

struct EdpLinkState {
    bool     auxReady         = false;
    bool     panelPowerOn     = false;
    bool     ddiBufferEnabled = false;
    bool     edidAttempted    = false;
    bool     edidAvailable    = false;
    uint32_t currentModeId    = 0;
};

class IntelXeDisplayEngine {
public:
    IntelXeDisplayEngine() = default;

    void reset();
    bool ingestSnapshots(const DisplayEngineSnapshot &deSnap,
                         const DisplayHardwareSnapshot &hwSnap);

    // Reads 128-byte EDID block 0 via I2C-over-AUX with bounded DEFER retries.
    // Returns false cleanly when IAuxTransport returns Disabled or error.
    static AuxStatus readEdidBlockOverAux(IAuxTransport &aux, uint8_t blockIndex,
                                          uint8_t outBlock[kEdidBlockSize]);

    bool configureFromEdid(const uint8_t *edidBytes, size_t edidLen);
    bool configureFromProbedSnapshot();
    void addScaledLaptopModes();
    bool selectMode(uint32_t modeId);

    PipelineState state() const { return fState; }
    const EdpLinkState &edpState() const { return fEdp; }
    const DisplayEngineSnapshot &deSnapshot() const { return fDeSnap; }
    const DisplayHardwareSnapshot &hwSnapshot() const { return fHwSnap; }
    const EdidInfo &edidInfo() const { return fEdid; }
    const DisplayModeTable &modes() const { return fModes; }
    const DisplayModeDesc *activeMode() const { return fModes.findById(fEdp.currentModeId); }

private:
    PipelineState           fState  = PipelineState::Uninitialized;
    EdpLinkState            fEdp {};
    DisplayEngineSnapshot   fDeSnap {};
    DisplayHardwareSnapshot fHwSnap {};
    EdidInfo                fEdid {};
    DisplayModeTable        fModes {};
    uint8_t                 fEdidRaw[kEdidBlockSize] {};
};

} // namespace IntelXe
