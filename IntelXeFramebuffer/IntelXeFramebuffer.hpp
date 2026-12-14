#pragma once

#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include "IntelXeDisplayEngine.hpp"
#include "IntelXeDisplayBackend.hpp"
#include "IntelXeGGTT.hpp"
#include "IntelXeMemoryManager.hpp"
#include "IntelXeSurfaceManager.hpp"

class IntelXePCI;

class IntelXeFramebuffer : public IOFramebuffer {
    OSDeclareDefaultStructors(IntelXeFramebuffer)

public:
    static constexpr IOSelect kIntelXeBacklightAttribute = 0x626B6C74U; // 'bklt'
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
    IOReturn setProperties(OSObject *properties) override;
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

    // Hardware cursor (Stage F.3)
    IOReturn setCursorImage(void *cursorImage) override;
    IOReturn setCursorState(SInt32 x, SInt32 y, bool visible) override;

    // Interrupt registration (Stage F.2 VBL)
    IOReturn registerForInterruptType(IOSelect interruptType, IOFBInterruptProc proc,
                                      OSObject *target, void *ref,
                                      void **interruptRef) override;
    IOReturn unregisterInterrupt(void *interruptRef) override;
    IOReturn setInterruptState(void *interruptRef, UInt32 state) override;

private:
    static void vblTimerFired(OSObject *owner, IOTimerEventSource *sender);
    void handleVblTick();
    bool initHardwareCursor();
    void teardownHardwareCursor();
    void initBacklightState();
    bool setBacklightDuty(uint32_t duty);
    bool applyHardwareDisplayMode(const IntelXe::DisplayModeDesc &mode);
    void teardownVblTimer();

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
    uint32_t                          fNativeWidth  = 1920U;
    uint32_t                          fNativeHeight = 1080U;

    // Stage F.2: VBL timer source (60 Hz)
    IOTimerEventSource               *fVblTimer = nullptr;
    uint64_t                          fVblCount = 0;

    // Stage F.3: Hardware cursor (64x64 / 128x128 / 256x256 ARGB8888 in GGTT)
    uint32_t                          fCursorMemId      = 0;
    uint32_t                          fCursorGgttEntry  = 0;
    uint32_t                          fCursorGgttOffset = 0;
    uint32_t                          fCursorPages      = 0;
    uint32_t                          fCursorMaxDim     = 64U;
    uint32_t                          fCursorCtlMode    = 0x27U;
    bool                              fHwCursorReady    = false;
    bool                              fCursorVisible    = false;

    // Stage F.3: Backlight PWM state
    uint32_t                          fPwmFreq          = 0;
    uint32_t                          fSavedPwmDuty     = 0;
    bool                              fBacklightReady   = false;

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
