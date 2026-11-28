#pragma once

#include <stdint.h>
#include "IntelXeAUX.hpp"
#include "IntelXeEDID.hpp"
#include "IntelXeDisplayMode.hpp"
#include "IntelXeFramebufferMemory.hpp"
#include "IntelXeMMIO.hpp"
#include "IntelXeDisplayDiagnostics.hpp"

namespace IntelXe {

enum class DisplayBackendKind : uint8_t {
    Software = 0,
    Hardware
};

// Abstract display backend (protected non-virtual dtor avoids __ZdlPv in XNU libkern).
class IDisplayBackend {
public:
    virtual DisplayBackendKind kind() const = 0;
    virtual bool initialize(const DisplayEngineSnapshot &deSnap,
                            const DisplayHardwareSnapshot &hwSnap) = 0;
    virtual void shutdown() = 0;
    virtual bool configureMode(const DisplayModeDesc &mode) = 0;
    virtual bool supportsHardwareScanout() const = 0;
    virtual AuxStatus readEdidBlock(uint8_t blockIndex, uint8_t outBlock[kEdidBlockSize]) = 0;

protected:
    ~IDisplayBackend() = default;
};

// Host-testable software framebuffer backend (allocates CPU-visible SoftwareBuffer in KERNEL).
class SoftwareDisplayBackend final : public IDisplayBackend {
public:
    SoftwareDisplayBackend() = default;
    ~SoftwareDisplayBackend() = default;

    DisplayBackendKind kind() const override { return DisplayBackendKind::Software; }
    bool initialize(const DisplayEngineSnapshot &deSnap,
                    const DisplayHardwareSnapshot &hwSnap) override;
    void shutdown() override;
    bool configureMode(const DisplayModeDesc &mode) override;
    bool supportsHardwareScanout() const override { return false; }
    AuxStatus readEdidBlock(uint8_t blockIndex, uint8_t outBlock[kEdidBlockSize]) override;

    const IntelXeFramebufferMemory &memory() const { return fMem; }
    bool isInitialized() const { return fInitialized; }

    // Host test helpers (no effect on KERNEL hardware paths)
    void setSimulateAllocFailure(bool fail) { fSimulateAllocFailure = fail; }
    const FramebufferLayout &simulatedLayout() const { return fSimLayout; }

private:
    IntelXeFramebufferMemory fMem {};
    FramebufferLayout        fSimLayout {};
    bool                     fInitialized = false;
    bool                     fSimulateAllocFailure = false;
};

// Tiger Lake Gen12 hardware display backend (explicitly disabled for mutations in current stage).
class IntelXeHardwareDisplayBackend final : public IDisplayBackend {
public:
    IntelXeHardwareDisplayBackend() = default;
    ~IntelXeHardwareDisplayBackend() = default;

    DisplayBackendKind kind() const override { return DisplayBackendKind::Hardware; }
    bool initialize(const DisplayEngineSnapshot &deSnap,
                    const DisplayHardwareSnapshot &hwSnap) override;
    void shutdown() override;
    bool configureMode(const DisplayModeDesc &mode) override;
    bool supportsHardwareScanout() const override { return false; }
    AuxStatus readEdidBlock(uint8_t blockIndex, uint8_t outBlock[kEdidBlockSize]) override;

    bool hasValidPrerequisites() const { return fPrereqsValid; }

private:
    IntelXeAUX              fAux {};
    DisplayEngineSnapshot   fDeSnap {};
    DisplayHardwareSnapshot fHwSnap {};
    bool                    fPrereqsValid = false;
};

} // namespace IntelXe
