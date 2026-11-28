#pragma once

#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "../Shared/IntelXeTypes.hpp"
#include "IntelXeMMIO.hpp"

class IntelXePCI : public IOService {
    OSDeclareDefaultStructors(IntelXePCI)

public:
    bool init(OSDictionary *dictionary = nullptr) override;
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

private:
    IOPCIDevice *fPciDevice = nullptr;
    bool         fPciOpen   = false;
    IntelXe::GpuIdentity fIdentity {};
    IntelXe::PciResourceInfo fBar0 {};
    IntelXe::PciResourceInfo fBar2 {};
    IntelXe::IntelXeMMIO fMmio {};

    bool readGpuIdentity();
    bool inspectPciBars();
    void logStolenMemoryConfig();
};
