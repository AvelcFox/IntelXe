#pragma once

#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "../Shared/IntelXeTypes.hpp"
#include "IntelXeMMIO.hpp"
#include "IntelXeDisplayDiagnostics.hpp"

class IntelXeFramebuffer;

class IntelXePCI : public IOService {
    OSDeclareDefaultStructors(IntelXePCI)

public:
    bool init(OSDictionary *dictionary = nullptr) override;
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

    const IntelXe::DisplayEngineSnapshot &displaySnapshot() const { return fDeSnap; }
    const IntelXe::DisplayHardwareSnapshot &hardwareSnapshot() const { return fHwSnap; }

private:
    IOPCIDevice *fPciDevice = nullptr;
    bool         fPciOpen   = false;
    IntelXe::GpuIdentity             fIdentity {};
    IntelXe::PciResourceInfo         fBar0 {};
    IntelXe::PciResourceInfo         fBar2 {};
    IntelXe::IntelXeMMIO             fMmio {};
    IntelXe::DisplayEngineSnapshot   fDeSnap {};
    IntelXe::DisplayHardwareSnapshot fHwSnap {};
    IntelXeFramebuffer              *fFramebuffer = nullptr;

    bool readGpuIdentity();
    bool inspectPciBars();
    void logStolenMemoryConfig();
    void publishFramebufferChild();
};
