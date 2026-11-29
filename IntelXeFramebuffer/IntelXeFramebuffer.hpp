#pragma once

#include <IOKit/graphics/IOFramebuffer.h>
#include "IntelXeDisplayEngine.hpp"
#include "IntelXeDisplayBackend.hpp"
#include "IntelXeGGTT.hpp"
#include "IntelXeMemoryManager.hpp"
#include "IntelXeSurfaceManager.hpp"

class IntelXePCI;

class IntelXeFramebuffer : public IOFramebuffer {
    OSDeclareDefaultStructors(IntelXeFramebuffer)

public:
    bool init(OSDictionary *dictionary = nullptr) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

    // IOFramebuffer lifecycle & memory
    IOReturn enableController(void) override;
    IODeviceMemory *getApertureRange(IOPixelAperture aperture) override;
    IODeviceMemory *getVRAMRange(void) override;

    // Display modes & pixel formats (pure virtuals)
    const char *getPixelFormats(void) override;
    IOItemCount getDisplayModeCount(void) override;
    IOReturn getDisplayModes(IODisplayModeID *allDisplayModes) override;
    IOReturn getInformationForDisplayMode(IODisplayModeID displayMode,
                                          IODisplayModeInformation *info) override;
    UInt64 getPixelFormatsForDisplayMode(IODisplayModeID displayMode, IOIndex depth) override;
    IOReturn getPixelInformation(IODisplayModeID displayMode, IOIndex depth,
                                 IOPixelAperture aperture, IOPixelInformation *pixelInfo) override;
    IOReturn getCurrentDisplayMode(IODisplayModeID *displayMode, IOIndex *depth) override;

    // Mode switching & timing
    IOReturn setDisplayMode(IODisplayModeID displayMode, IOIndex depth) override;
    IOReturn getTimingInfoForDisplayMode(IODisplayModeID displayMode,
                                         IOTimingInformation *info) override;

    // Connection, EDID & attributes
    IOItemCount getConnectionCount(void) override;
    IOReturn getAttribute(IOSelect attribute, uintptr_t *value) override;
    IOReturn setAttribute(IOSelect attribute, uintptr_t value) override;
    IOReturn getAttributeForConnection(IOIndex connectIndex, IOSelect attribute,
                                       uintptr_t *value) override;
    IOReturn setAttributeForConnection(IOIndex connectIndex, IOSelect attribute,
                                       uintptr_t value) override;
    bool hasDDCConnect(IOIndex connectIndex) override;
    IOReturn getDDCBlock(IOIndex connectIndex, UInt32 blockNumber,
                         IOSelect blockType, IOOptionBits options,
                         UInt8 *data, IOByteCount *length) override;
    IOReturn connectFlags(IOIndex connectIndex, IODisplayModeID displayMode,
                          IOOptionBits *flags) override;

    // Interrupt registration (safe storage; no fake IRQ firing)
    IOReturn registerForInterruptType(IOSelect interruptType, IOFBInterruptProc proc,
                                      OSObject *target, void *ref,
                                      void **interruptRef) override;
    IOReturn unregisterInterrupt(void *interruptRef) override;
    IOReturn setInterruptState(void *interruptRef, UInt32 state) override;

private:
    IntelXePCI                       *fProvider = nullptr;
    IntelXe::IntelXeDisplayEngine     fEngine {};
    IntelXe::SoftwareDisplayBackend   fSoftBackend {};
    IntelXe::IntelXeHardwareGgttBackend fHwGgttBackend {};
    IntelXe::IntelXeGGTT              fGgtt {};
    IntelXe::IntelXeMemoryManager     fMemMgr {};
    IntelXe::IntelXeSurfaceManager    fSurfMgr {};
    uint32_t                          fActiveSurfaceId   = 0;
    bool                              fControllerEnabled     = false;
    bool                              fStopped               = false;
    bool                              fUseGopScanoutBacking  = false;
    uint8_t                           fEdidBlock0[IntelXe::kEdidBlockSize] {};
    bool                              fHasEdid = false;
    UInt32                            fPowerState = 1;

    struct InterruptSlot {
        IOFBInterruptProc proc   = nullptr;
        OSObject         *target = nullptr;
        void             *ref    = nullptr;
        bool              enabled = false;
        bool              inUse   = false;
    };
    InterruptSlot fVblIrq {};
    InterruptSlot fHpdIrq {};
};
