#include "IntelXeFramebuffer.hpp"
#include "IntelXePCI.hpp"
#include "IntelXeRegisters.hpp"

#include <IOKit/IOLib.h>
#include <string.h>

#define XE_FB_LOG(fmt, ...) IOLog("[IntelXeFB] " fmt "\n", ##__VA_ARGS__)

OSDefineMetaClassAndStructors(IntelXeFramebuffer, IOFramebuffer)

bool IntelXeFramebuffer::init(OSDictionary *dictionary) {
    if (!IOFramebuffer::init(dictionary)) {
        return false;
    }
    fEngine.reset();
    return true;
}

bool IntelXeFramebuffer::start(IOService *provider) {
    XE_FB_LOG("start() enter");
    fProvider = OSDynamicCast(IntelXePCI, provider);
    if (!fProvider) {
        XE_FB_LOG("start() failed: provider is not IntelXePCI");
        return false;
    }

    if (!IOFramebuffer::start(provider)) {
        XE_FB_LOG("start() failed: IOFramebuffer::start() returned false");
        fProvider = nullptr;
        return false;
    }

    XE_FB_LOG("start() succeeded; waiting for enableController()");
    return true;
}

void IntelXeFramebuffer::stop(IOService *provider) {
    if (fStopped) {
        return;
    }
    fStopped = true;
    XE_FB_LOG("stop() enter");
    fControllerEnabled = false;
    teardownVblTimer();
    teardownHardwareCursor();
    if (fActiveSurfaceId != 0) {
        fSurfMgr.destroySurface(fActiveSurfaceId);
        fActiveSurfaceId = 0;
    }
    fSurfMgr.shutdown();
    fMemMgr.shutdown();
    fGgtt.reset();
    fSoftBackend.shutdown();
    fEngine.reset();
    fProvider = nullptr;
    IOFramebuffer::stop(provider);
}

void IntelXeFramebuffer::free() {
    teardownVblTimer();
    teardownHardwareCursor();
    if (fActiveSurfaceId != 0) {
        fSurfMgr.destroySurface(fActiveSurfaceId);
        fActiveSurfaceId = 0;
    }
    fSurfMgr.shutdown();
    fMemMgr.shutdown();
    fGgtt.reset();
    fSoftBackend.shutdown();
    IOFramebuffer::free();
}

IOReturn IntelXeFramebuffer::enableController(void) {
    XE_FB_LOG("enableController() enter");
    if (fControllerEnabled) {
        return kIOReturnSuccess;
    }
    if (!fProvider) {
        return kIOReturnNotReady;
    }

    const auto &deSnap = fProvider->displaySnapshot();
    const auto &hwSnap = fProvider->hardwareSnapshot();
    if (!fEngine.ingestSnapshots(deSnap, hwSnap)) {
        XE_FB_LOG("enableController(): Display snapshots unavailable");
        return kIOReturnDeviceError;
    }

    if (!fSoftBackend.initialize(deSnap, hwSnap)) {
        XE_FB_LOG("enableController(): SoftwareDisplayBackend initialization failed");
        return kIOReturnError;
    }

    // Attempt live EDID over DDI_AUX_A only when opted in (-intelxe_live_aux=1);
    // by default synthesize a valid 1920x1080@60Hz eDP EDID 1.4 without touching AUX MMIO at boot.
    IntelXe::AuxStatus auxSt = IntelXe::AuxStatus::Disabled;
    int liveAuxOptIn = 0;
    if (PE_parse_boot_argn("-intelxe_live_aux", &liveAuxOptIn, sizeof(liveAuxOptIn)) && liveAuxOptIn == 1) {
        IntelXe::IAuxTransport *liveAux = fProvider->auxTransport();
        if (liveAux) {
            auxSt = IntelXe::IntelXeDisplayEngine::readEdidBlockOverAux(*liveAux, 0, fEdidBlock0);
        }
    }
    if (auxSt == IntelXe::AuxStatus::Ok &&
        fEngine.configureFromEdid(fEdidBlock0, sizeof(fEdidBlock0))) {
        fHasEdid = true;
        setProperty("IODisplayEDID", fEdidBlock0, sizeof(fEdidBlock0));
        setProperty("IntelXeFB-EdidSource", "LiveAUX");
        XE_FB_LOG("enableController(): Configured mode table from live eDP EDID");
    } else {
        static constexpr uint8_t kSyntheticEdid1080p60[128] = {
            0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, // Header
            0x26, 0xCD, 0x78, 0x9A, 0x01, 0x00, 0x00, 0x00, // Manufacturer "IXE", Product 0x9A78
            0x01, 0x20,                                     // Week 1, Year 2022
            0x01, 0x04,                                     // EDID 1.4
            0x95, 0x22, 0x13, 0x78, 0x02,                   // Digital 6bpc eDP, 34x19 cm (15.6"), gamma 2.2
            0xEE, 0x95, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54, // Chromaticity
            0x00, 0x00, 0x00,                               // Established timings
            0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, // Standard timings (unused)
            0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
            // Detailed Timing Descriptor #1: 1920x1080 @ 60.00 Hz (148.50 MHz)
            // Pixel clock = 14850 (0x3A02), HActive=1920 (0x780), HBlank=280 (0x118)
            // VActive=1080 (0x438), VBlank=45 (0x02D), HSyncOff=88, HSyncW=44, VSyncOff=4, VSyncW=5
            0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40,
            0x58, 0x2C, 0x45, 0x00, 0x58, 0xC1, 0x10, 0x00,
            0x00, 0x1E,
            // Descriptor #2: Monitor Name "IntelXe eDP"
            0x00, 0x00, 0x00, 0xFC, 0x00, 'I', 'n', 't', 'e', 'l', 'X', 'e', ' ', 'e', 'D', 'P', '\n', ' ',
            // Descriptor #3 & #4: Dummy
            0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00 // Extension count = 0, checksum filled below
        };
        memcpy(fEdidBlock0, kSyntheticEdid1080p60, sizeof(fEdidBlock0));
        uint8_t sum = 0;
        for (size_t i = 0; i < 127U; ++i) {
            sum = static_cast<uint8_t>(sum + fEdidBlock0[i]);
        }
        fEdidBlock0[127] = static_cast<uint8_t>(256U - sum);

        if (fEngine.configureFromEdid(fEdidBlock0, sizeof(fEdidBlock0))) {
            fHasEdid = true;
            setProperty("IODisplayEDID", fEdidBlock0, sizeof(fEdidBlock0));
            setProperty("IntelXeFB-EdidSource", "SyntheticFallback");
            XE_FB_LOG("enableController(): Configured 1920x1080@60Hz from synthetic eDP EDID (AUX=%u)",
                      static_cast<unsigned>(auxSt));
        } else {
            fHasEdid = false;
            if (!fEngine.configureFromProbedSnapshot()) {
                XE_FB_LOG("enableController(): No valid display mode from EDID or UEFI snapshot");
                fSoftBackend.shutdown();
                return kIOReturnUnsupported;
            }
            XE_FB_LOG("enableController(): Configured mode from UEFI snapshot (AUX status=%u)",
                      static_cast<unsigned>(auxSt));
        }
    }

    int scaledOptIn = 0;
    if (PE_parse_boot_argn("-intelxe_scaled_modes", &scaledOptIn, sizeof(scaledOptIn)) && scaledOptIn == 1) {
        fEngine.addScaledLaptopModes();
    }

    const IntelXe::DisplayModeDesc *active = fEngine.activeMode();
    if (!active) {
        fSoftBackend.shutdown();
        return kIOReturnError;
    }
    fNativeWidth  = active->width;
    fNativeHeight = active->height;

    if (!fSoftBackend.configureMode(*active)) {
        XE_FB_LOG("enableController(): Software framebuffer allocation failed");
        fSoftBackend.shutdown();
        return kIOReturnNoMemory;
    }

    // Initialize GPU memory & GGTT subsystems (GGTT hardware backend remains read-only/disabled;
    // reserve low 32 MB of GGTT to protect any active UEFI GOP framebuffer at offset 0).
    if (fGgtt.initialize(IntelXe::kGgttMaxApertureBytes, 32ULL * 1024ULL * 1024ULL,
                         IntelXe::kExpectedGmadrSize, &fHwGgttBackend) &&
        fMemMgr.initialize(IntelXe::kDefaultGraphicsBudgetBytes, &fGgtt) &&
        fSurfMgr.initialize(&fMemMgr)) {
        IntelXe::SurfaceCreateParams surfParams {};
        surfParams.width       = active->width;
        surfParams.height      = active->height;
        surfParams.format      = IntelXe::PixelFormatKind::XRGB8888;
        surfParams.tiling      = IntelXe::TilingMode::Linear;
        surfParams.cpuVisible  = true;
        surfParams.scanoutGoal = true;

        if (fSurfMgr.createSurface(surfParams, fActiveSurfaceId)) {
            const auto *surf = fSurfMgr.getSurface(fActiveSurfaceId);
            if (surf) {
                setProperty("IntelXeFB-SurfaceId", fActiveSurfaceId, 32);
                setProperty("IntelXeFB-Stride64B", surf->layout.strideUnits64B, 32);
                setProperty("IntelXeFB-ScanoutEligible", surf->scanoutEligible);
            }
        }
    }

    int hwScanoutOptIn = 0;
    const bool hasOptInArg =
        PE_parse_boot_argn(IntelXe::kBootArgHwScanout, &hwScanoutOptIn, sizeof(hwScanoutOptIn));
    setProperty("IntelXeFB-HwScanoutOptIn", hasOptInArg && hwScanoutOptIn == 1);

    const IntelXe::SurfaceDesc *gopSurf =
        fProvider->isGopScanoutActive() ? fProvider->gopScanoutSurface() : nullptr;
    if (gopSurf && gopSurf->cpuPhysAddr != 0 && gopSurf->layout.surfaceSizeBytes > 0) {
        fUseGopScanoutBacking = true;
        setProperty("IntelXeFB-Backend", "GopScanoutGGTT");
        setProperty("IntelXeFB-Stage", "F-LiveDesktop");
        setProperty("IntelXeFB-GopPhys", gopSurf->cpuPhysAddr, 64);
        setProperty("IntelXeFB-BytesPerRow", gopSurf->layout.strideBytes, 32);
        setProperty("IOFBIntegrated", kOSBooleanTrue);
        setProperty("IOFBMemorySize", gopSurf->layout.surfaceSizeBytes, 64);
        setProperty("IOFBNeedsRefresh", kOSBooleanFalse);
    } else {
        fUseGopScanoutBacking = false;
        setProperty("IntelXeFB-Backend", "SoftwareBuffer");
        setProperty("IntelXeFB-BytesPerRow", fSoftBackend.memory().layout().bytesPerRow, 32);
    }
    setProperty("IntelXeFB-Width", active->width, 32);
    setProperty("IntelXeFB-Height", active->height, 32);

    // Stage F.2: Setup 60 Hz VBL timer on our WorkLoop (safe, no GT interrupt storm)
    IOWorkLoop *wl = getWorkLoop();
    if (wl && !fVblTimer) {
        fVblTimer = IOTimerEventSource::timerEventSource(this, &IntelXeFramebuffer::vblTimerFired);
        if (fVblTimer) {
            if (wl->addEventSource(fVblTimer) != kIOReturnSuccess) {
                fVblTimer->release();
                fVblTimer = nullptr;
            }
        }
    }

    // Stage F.3: Initialize hardware cursor (64x64 ARGB8888) and backlight PWM state
    if (fUseGopScanoutBacking) {
        initHardwareCursor();
        initBacklightState();
    }

    fControllerEnabled = true;
    XE_FB_LOG("enableController() ready: %ux%u (%s)", active->width, active->height,
              fUseGopScanoutBacking ? "GopScanoutGGTT" : "SoftwareBuffer");
    return kIOReturnSuccess;
}

IODeviceMemory *IntelXeFramebuffer::getApertureRange(IOPixelAperture aperture) {
    if (aperture != kIOFBSystemAperture || !fControllerEnabled) {
        return nullptr;
    }
    if (fUseGopScanoutBacking && fProvider) {
        const IntelXe::SurfaceDesc *gopSurf = fProvider->gopScanoutSurface();
        const uint64_t bar2Phys   = fProvider->bar2PhysAddr();
        const uint64_t bar2Size   = fProvider->bar2Size();
        const uint64_t ggttOffset = fProvider->gopScanoutGgttOffset();
        if (!gopSurf || gopSurf->layout.surfaceSizeBytes == 0) {
            return nullptr;
        }
        const bool inBar2 =
            (bar2Phys != 0 && ggttOffset != IntelXe::kInvalidGgttOffset &&
             ggttOffset < bar2Size &&
             gopSurf->layout.surfaceSizeBytes <= (bar2Size - ggttOffset));
        const IOPhysicalAddress apPhys =
            inBar2
                ? static_cast<IOPhysicalAddress>(bar2Phys + ggttOffset)
                : static_cast<IOPhysicalAddress>(gopSurf->cpuPhysAddr);
        if (apPhys == 0) {
            return nullptr;
        }
        // Switch PLANE_SURF_A to our scanout backing when WindowServer maps the system aperture.
        (void)fProvider->setScanoutVisible(true);
        return IODeviceMemory::withRange(
            apPhys,
            static_cast<IOPhysicalLength>(gopSurf->layout.surfaceSizeBytes));
    }
    return fSoftBackend.memory().createApertureDeviceMemory();
}

IODeviceMemory *IntelXeFramebuffer::getVRAMRange(void) {
    if (fUseGopScanoutBacking && fProvider) {
        const uint64_t bar2Phys = fProvider->bar2PhysAddr();
        const uint64_t bar2Size = fProvider->bar2Size();
        if (bar2Phys != 0 && bar2Size > 0) {
            return IODeviceMemory::withRange(
                static_cast<IOPhysicalAddress>(bar2Phys),
                static_cast<IOPhysicalLength>(bar2Size));
        }
    }
    // SoftwareBuffer resides in system RAM, NOT dedicated VRAM.
    return nullptr;
}

const char *IntelXeFramebuffer::getPixelFormats(void) {
    return IO32BitDirectPixels "\0";
}

IOItemCount IntelXeFramebuffer::getDisplayModeCount(void) {
    return static_cast<IOItemCount>(fEngine.modes().count());
}

IOReturn IntelXeFramebuffer::getDisplayModes(IODisplayModeID *allDisplayModes) {
    if (!allDisplayModes) {
        return kIOReturnBadArgument;
    }
    const size_t cnt = fEngine.modes().count();
    for (size_t i = 0; i < cnt; ++i) {
        const auto *m = fEngine.modes().at(i);
        allDisplayModes[i] = m ? static_cast<IODisplayModeID>(m->modeId) : 0;
    }
    return (cnt > 0) ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn IntelXeFramebuffer::getInformationForDisplayMode(IODisplayModeID displayMode,
                                                         IODisplayModeInformation *info) {
    if (!info) {
        return kIOReturnBadArgument;
    }
    const auto *m = fEngine.modes().findById(static_cast<uint32_t>(displayMode));
    if (!m) {
        return kIOReturnBadArgument;
    }
    bzero(info, sizeof(*info));
    info->nominalWidth  = m->width;
    info->nominalHeight = m->height;
    info->refreshRate   = static_cast<IOFixed1616>(m->refresh16_16);
    info->maxDepthIndex = 0;
    info->flags         = kDisplayModeValidFlag | kDisplayModeSafeFlag |
                          kDisplayModeBuiltInFlag |
                          (m->isDefault ? kDisplayModeDefaultFlag : 0U) |
                          (m->isNative ? kDisplayModeNativeFlag : 0U);
    if (m->detailedTiming.valid) {
        info->imageWidth  = m->detailedTiming.widthMm;
        info->imageHeight = m->detailedTiming.heightMm;
    }
    return kIOReturnSuccess;
}

UInt64 IntelXeFramebuffer::getPixelFormatsForDisplayMode(IODisplayModeID, IOIndex) {
    return 0;
}

IOReturn IntelXeFramebuffer::getPixelInformation(IODisplayModeID displayMode, IOIndex depth,
                                                 IOPixelAperture aperture,
                                                 IOPixelInformation *pixelInfo) {
    if (!pixelInfo || aperture != kIOFBSystemAperture || depth != 0) {
        return kIOReturnBadArgument;
    }
    const auto *m = fEngine.modes().findById(static_cast<uint32_t>(displayMode));
    if (!m) {
        return kIOReturnBadArgument;
    }
    const auto fmt = IntelXe::DisplayModeTable::defaultPixelFormat();
    bzero(pixelInfo, sizeof(*pixelInfo));
    pixelInfo->bytesPerRow      = m->bytesPerRow;
    pixelInfo->bytesPerPlane    = m->bytesPerRow * m->height;
    pixelInfo->bitsPerPixel     = fmt.bitsPerPixel;
    pixelInfo->pixelType        = kIORGBDirectPixels;
    pixelInfo->componentCount   = fmt.componentCount;
    pixelInfo->bitsPerComponent = fmt.bitsPerComponent;
    pixelInfo->componentMasks[0] = fmt.redMask;
    pixelInfo->componentMasks[1] = fmt.greenMask;
    pixelInfo->componentMasks[2] = fmt.blueMask;
    strlcpy(pixelInfo->pixelFormat, IO32BitDirectPixels, sizeof(pixelInfo->pixelFormat));
    pixelInfo->activeWidth      = m->width;
    pixelInfo->activeHeight     = m->height;
    return kIOReturnSuccess;
}

IOReturn IntelXeFramebuffer::getCurrentDisplayMode(IODisplayModeID *displayMode, IOIndex *depth) {
    if (!displayMode || !depth) {
        return kIOReturnBadArgument;
    }
    const auto *m = fEngine.activeMode();
    if (!m) {
        return kIOReturnNotReady;
    }
    *displayMode = static_cast<IODisplayModeID>(m->modeId);
    *depth       = 0;
    return kIOReturnSuccess;
}

IOReturn IntelXeFramebuffer::setDisplayMode(IODisplayModeID displayMode, IOIndex depth) {
    if (depth != 0) {
        return kIOReturnBadArgument;
    }
    const auto *m = fEngine.modes().findById(static_cast<uint32_t>(displayMode));
    if (!m) {
        return kIOReturnBadArgument;
    }
    if (fUseGopScanoutBacking && !applyHardwareDisplayMode(*m)) {
        return kIOReturnDeviceError;
    }
    if (!fSoftBackend.configureMode(*m)) {
        return kIOReturnNoMemory;
    }
    fEngine.selectMode(m->modeId);
    setProperty("IntelXeFB-Width", m->width, 32);
    setProperty("IntelXeFB-Height", m->height, 32);
    setProperty("IntelXeFB-BytesPerRow", m->bytesPerRow, 32);
    return kIOReturnSuccess;
}

bool IntelXeFramebuffer::applyHardwareDisplayMode(const IntelXe::DisplayModeDesc &mode) {
    if (!fProvider || !fProvider->mmio().isWritable() ||
        mode.width == 0U || mode.height == 0U ||
        mode.width > fNativeWidth || mode.height > fNativeHeight) {
        return false;
    }
    const uint64_t ggttOff = fProvider->gopScanoutGgttOffset();
    if (ggttOff == IntelXe::kInvalidGgttOffset) {
        return false;
    }

    // Native mode matches the live UEFI GOP Pipe A timings: do not touch PIPE_SRCSZ_A or PS_CTL_1_A
    // on an active eDP pipe; only switch PLANE_SURF_A to our framebuffer backing.
    if (mode.width == fNativeWidth && mode.height == fNativeHeight) {
        return fProvider->setScanoutVisible(true);
    }

    auto &mmio = fProvider->mmio();
    const uint32_t strideUnits = (mode.bytesPerRow / 64U) & IntelXe::Regs::kPlaneStrideMask;
    const uint32_t planeSize   = ((mode.height - 1U) << 16) | (mode.width - 1U);
    const uint32_t pipeSrcSz   = ((mode.width - 1U) << 16) | (mode.height - 1U);

    bool ok = mmio.write32(IntelXe::Regs::kPlaneStrideA, strideUnits) &&
              mmio.write32(IntelXe::Regs::kPlaneSizeA, planeSize) &&
              mmio.write32(IntelXe::Regs::kPipeSrcSzA, pipeSrcSz);
    if (!ok) {
        return false;
    }

    const uint32_t winSz = (fNativeWidth << 16) | fNativeHeight;
    const uint32_t psCtl = IntelXe::Regs::kPsCtlScalerEn |
                           IntelXe::Regs::kPsCtlBindingPipe |
                           IntelXe::Regs::kPsCtlFilterMedium;
    ok = mmio.write32(IntelXe::Regs::kPsWinPos1A, 0U) &&
         mmio.write32(IntelXe::Regs::kPsWinSz1A, winSz) &&
         mmio.write32(IntelXe::Regs::kPsCtl1A, psCtl);
    if (!ok) {
        return false;
    }

    const uint32_t activeOff = fProvider->commandSubmit().isInitialized()
        ? fProvider->commandSubmit().activeScanoutGgttOffset()
        : static_cast<uint32_t>(ggttOff);
    return mmio.write32(IntelXe::Regs::kPlaneSurfA, activeOff & IntelXe::Regs::kPlaneSurfAddrMask);
}

IOReturn IntelXeFramebuffer::getTimingInfoForDisplayMode(IODisplayModeID displayMode,
                                                        IOTimingInformation *info) {
    if (!info) {
        return kIOReturnBadArgument;
    }
    const auto *m = fEngine.modes().findById(static_cast<uint32_t>(displayMode));
    if (!m) {
        return kIOReturnBadArgument;
    }
    bzero(info, sizeof(*info));
    info->appleTimingID = 0; // timingInvalid
    if (!m->detailedTiming.valid) {
        return kIOReturnUnsupported;
    }
    const auto &t = m->detailedTiming;
    info->flags = kIODetailedTimingValid;
    info->detailedInfo.v2.pixelClock               = static_cast<UInt64>(t.pixelClockKhz) * 1000ULL;
    info->detailedInfo.v2.horizontalActive         = t.hActive;
    info->detailedInfo.v2.horizontalBlanking       = t.hBlank;
    info->detailedInfo.v2.horizontalSyncOffset     = t.hSyncOffset;
    info->detailedInfo.v2.horizontalSyncPulseWidth = t.hSyncWidth;
    info->detailedInfo.v2.verticalActive           = t.vActive;
    info->detailedInfo.v2.verticalBlanking         = t.vBlank;
    info->detailedInfo.v2.verticalSyncOffset       = t.vSyncOffset;
    info->detailedInfo.v2.verticalSyncPulseWidth   = t.vSyncWidth;
    return kIOReturnSuccess;
}

IOItemCount IntelXeFramebuffer::getConnectionCount(void) {
    return 1;
}

IOReturn IntelXeFramebuffer::setProperties(OSObject *properties) {
    auto *dict = OSDynamicCast(OSDictionary, properties);
    if (dict && fBacklightReady && fPwmFreq > 0U) {
        if (auto *num = OSDynamicCast(OSNumber, dict->getObject("brightness"))) {
            const uint32_t val = num->unsigned32BitValue();
            // Accept either raw duty (0..fPwmFreq) or normalized 0..1024
            const uint32_t duty = (val <= 1024U && fPwmFreq > 1024U)
                ? static_cast<uint32_t>((static_cast<uint64_t>(val) * fPwmFreq) / 1024ULL)
                : val;
            if (setBacklightDuty(duty)) {
                return kIOReturnSuccess;
            }
        }
    }
    return IOFramebuffer::setProperties(properties);
}

IOReturn IntelXeFramebuffer::getAttribute(IOSelect attribute, uintptr_t *value) {
    if (!value) {
        return kIOReturnBadArgument;
    }
    switch (attribute) {
        case kIOHardwareCursorAttribute:
            *value = fHwCursorReady ? 1U : 0U;
            return kIOReturnSuccess;
        case kIOPowerAttribute:
            *value = fPowerState;
            return kIOReturnSuccess;
        case kIntelXeBacklightAttribute:
            *value = fBacklightReady ? fSavedPwmDuty : 0U;
            return fBacklightReady ? kIOReturnSuccess : kIOReturnUnsupported;
        default:
            return IOFramebuffer::getAttribute(attribute, value);
    }
}

IOReturn IntelXeFramebuffer::setAttribute(IOSelect attribute, uintptr_t value) {
    if (attribute == kIntelXeBacklightAttribute) {
        return setBacklightDuty(static_cast<uint32_t>(value))
            ? kIOReturnSuccess : kIOReturnUnsupported;
    }
    if (attribute == kIOPowerAttribute) {
        const UInt32 newState = static_cast<UInt32>(value);
        if (newState == 0 && fPowerState != 0) {
            handleEvent(kIOFBNotifyWillPowerOff, nullptr);
            if (fVblTimer) {
                fVblTimer->cancelTimeout();
            }
            if (fProvider && fProvider->mmio().isWritable()) {
                if (fBacklightReady) {
                    uint32_t curDuty = 0;
                    if (fProvider->mmio().read32(IntelXe::Regs::kBxtBlcPwmDuty1, curDuty)) {
                        fSavedPwmDuty = curDuty;
                    }
                    (void)fProvider->mmio().write32(IntelXe::Regs::kBxtBlcPwmDuty1, 0U);
                }
                if (fHwCursorReady) {
                    fProvider->mmio().write32(IntelXe::Regs::kCurCtlA, IntelXe::Regs::kCurCtlModeDisable);
                    fProvider->mmio().write32(IntelXe::Regs::kCurBaseA, fCursorGgttOffset);
                }
            }
        } else if (newState != 0 && fPowerState == 0) {
            if (fProvider && fProvider->mmio().isWritable()) {
                (void)fProvider->wakeDisplayIfNeeded();
                if (fUseGopScanoutBacking) {
                    const auto *curMode = fEngine.activeMode();
                    if (curMode) {
                        (void)applyHardwareDisplayMode(*curMode);
                    } else {
                        const uint64_t ggttOff = fProvider->gopScanoutGgttOffset();
                        if (ggttOff != IntelXe::kInvalidGgttOffset) {
                            fProvider->mmio().write32(
                                IntelXe::Regs::kPlaneSurfA,
                                static_cast<uint32_t>(ggttOff) & IntelXe::Regs::kPlaneSurfAddrMask);
                        }
                    }
                }
                if (fBacklightReady && fSavedPwmDuty > 0) {
                    fProvider->mmio().write32(IntelXe::Regs::kBxtBlcPwmDuty1, fSavedPwmDuty);
                }
            }
            handleEvent(kIOFBNotifyDidPowerOn, nullptr);
            if (fVblTimer && fVblIrq.enabled && !fStopped) {
                fVblTimer->setTimeoutUS(16667U);
            }
        }
        fPowerState = newState;
        return kIOReturnSuccess;
    }
    return IOFramebuffer::setAttribute(attribute, value);
}

IOReturn IntelXeFramebuffer::getAttributeForConnection(IOIndex connectIndex, IOSelect attribute,
                                                       uintptr_t *value) {
    if (connectIndex != 0) {
        return kIOReturnBadArgument;
    }
    if (attribute == kConnectionSupportsHLDDCSense) {
        return fHasEdid ? kIOReturnSuccess : kIOReturnUnsupported;
    }
    if (attribute == kConnectionCheckEnable || attribute == kConnectionEnable) {
        if (!value) {
            return kIOReturnBadArgument;
        }
        *value = fControllerEnabled ? 1U : 0U;
        return kIOReturnSuccess;
    }
    if (attribute == kConnectionPower) {
        if (!value) {
            return kIOReturnBadArgument;
        }
        *value = fPowerState;
        return kIOReturnSuccess;
    }
    if (attribute == kIntelXeBacklightAttribute) {
        if (!value) {
            return kIOReturnBadArgument;
        }
        *value = fBacklightReady ? fSavedPwmDuty : 0U;
        return fBacklightReady ? kIOReturnSuccess : kIOReturnUnsupported;
    }
    return IOFramebuffer::getAttributeForConnection(connectIndex, attribute, value);
}

IOReturn IntelXeFramebuffer::setAttributeForConnection(IOIndex connectIndex, IOSelect attribute,
                                                       uintptr_t value) {
    if (connectIndex != 0) {
        return kIOReturnBadArgument;
    }
    if (attribute == kConnectionPower) {
        return setAttribute(kIOPowerAttribute, value);
    }
    if (attribute == kIntelXeBacklightAttribute) {
        return setBacklightDuty(static_cast<uint32_t>(value))
            ? kIOReturnSuccess : kIOReturnUnsupported;
    }
    return IOFramebuffer::setAttributeForConnection(connectIndex, attribute, value);
}

bool IntelXeFramebuffer::hasDDCConnect(IOIndex connectIndex) {
    return (connectIndex == 0) && fHasEdid;
}

IOReturn IntelXeFramebuffer::getDDCBlock(IOIndex connectIndex, UInt32 blockNumber,
                                         IOSelect blockType, IOOptionBits,
                                         UInt8 *data, IOByteCount *length) {
    if (connectIndex != 0 || blockType != kIODDCBlockTypeEDID || !data || !length) {
        return kIOReturnBadArgument;
    }
    if (!fHasEdid || blockNumber != 1) {
        return kIOReturnUnsupported;
    }
    const IOByteCount toCopy = (*length < IntelXe::kEdidBlockSize)
                                   ? *length
                                   : IntelXe::kEdidBlockSize;
    memcpy(data, fEdidBlock0, static_cast<size_t>(toCopy));
    *length = toCopy;
    return kIOReturnSuccess;
}

IOReturn IntelXeFramebuffer::connectFlags(IOIndex connectIndex, IODisplayModeID displayMode,
                                          IOOptionBits *flags) {
    if (connectIndex != 0 || !flags) {
        return kIOReturnBadArgument;
    }
    const auto *m = fEngine.modes().findById(static_cast<uint32_t>(displayMode));
    if (!m) {
        return kIOReturnBadArgument;
    }
    *flags = kDisplayModeValidFlag | kDisplayModeSafeFlag |
             (m->isDefault ? kDisplayModeDefaultFlag : 0U);
    return kIOReturnSuccess;
}

IOReturn IntelXeFramebuffer::registerForInterruptType(IOSelect interruptType,
                                                      IOFBInterruptProc proc,
                                                      OSObject *target, void *ref,
                                                      void **interruptRef) {
    if (!proc || !interruptRef) {
        return kIOReturnBadArgument;
    }
    InterruptSlot *slot = nullptr;
    if (interruptType == kIOFBVBLInterruptType) {
        slot = &fVblIrq;
    } else if (interruptType == kIOFBConnectInterruptType) {
        slot = &fHpdIrq;
    } else {
        return kIOReturnUnsupported;
    }
    slot->proc    = proc;
    slot->target  = target;
    slot->ref     = ref;
    slot->enabled = false;
    slot->inUse   = true;
    *interruptRef = slot;
    return kIOReturnSuccess;
}

IOReturn IntelXeFramebuffer::unregisterInterrupt(void *interruptRef) {
    if (interruptRef == &fVblIrq) {
        if (fVblTimer) {
            fVblTimer->cancelTimeout();
        }
        fVblIrq = {};
        return kIOReturnSuccess;
    }
    if (interruptRef == &fHpdIrq) {
        fHpdIrq = {};
        return kIOReturnSuccess;
    }
    return kIOReturnBadArgument;
}

IOReturn IntelXeFramebuffer::setInterruptState(void *interruptRef, UInt32 state) {
    if (interruptRef == &fVblIrq && fVblIrq.inUse) {
        fVblIrq.enabled = (state != 0);
        if (fVblTimer) {
            if (fVblIrq.enabled && !fStopped) {
                if (fUseGopScanoutBacking && fProvider) {
                    (void)fProvider->setScanoutVisible(true);
                }
                fVblTimer->setTimeoutUS(16667U);
            } else {
                fVblTimer->cancelTimeout();
            }
        }
        return kIOReturnSuccess;
    }
    if (interruptRef == &fHpdIrq && fHpdIrq.inUse) {
        fHpdIrq.enabled = (state != 0);
        return kIOReturnSuccess;
    }
    return kIOReturnBadArgument;
}

void IntelXeFramebuffer::vblTimerFired(OSObject *owner, IOTimerEventSource *) {
    auto *self = OSDynamicCast(IntelXeFramebuffer, owner);
    if (self) {
        self->handleVblTick();
    }
}

void IntelXeFramebuffer::handleVblTick() {
    if (fStopped || !fControllerEnabled || !fVblIrq.inUse || !fVblIrq.enabled) {
        return;
    }
    ++fVblCount;
    if (fVblIrq.proc) {
        fVblIrq.proc(fVblIrq.target, fVblIrq.ref);
    }
    uint32_t nextTimeoutUs = 16667U;
    if (fProvider && fProvider->mmio().isMapped()) {
        uint32_t dsl = 0;
        if (fProvider->mmio().read32(IntelXe::Regs::kPipeDslA, dsl)) {
            const uint32_t scanline = dsl & 0x1FFFU;
            // Align next VBL tick toward vertical blanking (~line 1080 of 1125)
            if (scanline < fNativeHeight && fNativeHeight > 0U) {
                const uint32_t remaining = fNativeHeight - scanline;
                const uint32_t estUs = (remaining * 16667U) / (fNativeHeight + 45U);
                if (estUs >= 2000U && estUs <= 16667U) {
                    nextTimeoutUs = estUs;
                }
            }
        }
    }
    if (fVblTimer && fVblIrq.enabled && !fStopped) {
        fVblTimer->setTimeoutUS(nextTimeoutUs);
    }
}

void IntelXeFramebuffer::teardownVblTimer() {
    if (fVblTimer) {
        fVblTimer->cancelTimeout();
        IOWorkLoop *wl = getWorkLoop();
        if (wl) {
            wl->removeEventSource(fVblTimer);
        }
        fVblTimer->release();
        fVblTimer = nullptr;
    }
}

void IntelXeFramebuffer::initBacklightState() {
    if (!fProvider) {
        return;
    }
    uint32_t ctl = 0, freq = 0, duty = 0;
    if (fProvider->mmio().read32(IntelXe::Regs::kBxtBlcPwmCtl1, ctl) &&
        fProvider->mmio().read32(IntelXe::Regs::kBxtBlcPwmFreq1, freq) &&
        fProvider->mmio().read32(IntelXe::Regs::kBxtBlcPwmDuty1, duty) &&
        freq > 0) {
        fPwmFreq        = freq;
        fSavedPwmDuty   = duty;
        fBacklightReady = true;
        setProperty("IntelXeFB-BacklightFreq", fPwmFreq, 32);
        setProperty("IntelXeFB-BacklightDuty", fSavedPwmDuty, 32);
        XE_FB_LOG("Backlight PWM detected: ctl=0x%08x freq=%u duty=%u", ctl, freq, duty);
    }
}

bool IntelXeFramebuffer::setBacklightDuty(uint32_t duty) {
    if (!fBacklightReady || !fProvider || !fProvider->mmio().isWritable() || fPwmFreq == 0U) {
        return false;
    }
    const uint32_t clamped = (duty > fPwmFreq) ? fPwmFreq : duty;
    if (!fProvider->mmio().write32(IntelXe::Regs::kBxtBlcPwmDuty1, clamped)) {
        return false;
    }
    fSavedPwmDuty = clamped;
    setProperty("IntelXeFB-BacklightDuty", fSavedPwmDuty, 32);
    return true;
}

bool IntelXeFramebuffer::initHardwareCursor() {
    if (!fProvider || !fProvider->isGopScanoutActive() || !fProvider->mmio().isWritable()) {
        return false;
    }

    auto &memMgr = fProvider->gopMemMgr();
    auto &hwGgtt = fProvider->hwGgtt();
    if (!memMgr.isInitialized() || !hwGgtt.isWritable()) {
        return false;
    }

    const uint32_t baseEntry = (fProvider->gopScanoutStartEntry() + fProvider->gopScanoutPageCount() + 3U) & ~3U;
    if (baseEntry == 0) {
        return false;
    }

    // Try 256x256 (64 pages = 256 KB), then 128x128 (16 pages), then 64x64 (4 pages)
    static constexpr uint32_t kTryDims[3]  = { 256U, 128U, 64U };
    static constexpr uint32_t kTryPages[3] = { 64U,  16U,  4U  };

    uint32_t chosenDim = 0;
    uint32_t kCursorPages = 0;
    for (uint32_t idx = 0; idx < 3U; ++idx) {
        const uint32_t pages = kTryPages[idx];
        if ((baseEntry + pages) > 0x10000U) {
            continue;
        }
        bool rangeFree = true;
        for (uint32_t i = 0; i < pages; ++i) {
            uint64_t existingPte = 0;
            if (!hwGgtt.readPte(baseEntry + i, existingPte) || existingPte != 0ULL) {
                rangeFree = false;
                break;
            }
        }
        if (rangeFree) {
            chosenDim = kTryDims[idx];
            kCursorPages = pages;
            break;
        }
    }
    if (kCursorPages == 0) {
        return false;
    }
    const uint32_t kCursorBytes = kCursorPages * IntelXe::kGgttPageSize;

    uint32_t memId = 0;
    if (!memMgr.allocate(kCursorBytes, IntelXe::kGgttPageSize,
                         IntelXe::MemoryUsage::Surface,
                         IntelXe::MemFlags::CpuVisible | IntelXe::MemFlags::GpuVisible,
                         memId)) {
        return false;
    }

    auto clearCursorRange = [&]() {
        bool writesOk = true;
        for (uint32_t i = 0; i < kCursorPages; ++i) {
            if (!hwGgtt.writePte(baseEntry + i, 0ULL)) {
                writesOk = false;
            }
        }
        return writesOk && hwGgtt.flushTlb();
    };

    bool mapOk = true;
    for (uint32_t i = 0; i < kCursorPages; ++i) {
        const uint64_t phys = memMgr.getPagePhysAddr(memId, i);
        uint64_t pte = 0;
        if (phys == 0 ||
            !IntelXe::IntelXeGGTT::encodePte(phys, IntelXe::GgttCachePolicy::Uncached, true, pte) ||
            !hwGgtt.writePte(baseEntry + i, pte)) {
            mapOk = false;
            break;
        }
    }
    if (mapOk) {
        mapOk = hwGgtt.flushTlb();
    }
    if (!mapOk) {
        if (!clearCursorRange()) {
            XE_FB_LOG("WARNING: cursor GGTT rollback failed; pinning GPU backing memory");
            memMgr.abandonAndPinAll();
        } else {
            memMgr.release(memId);
        }
        return false;
    }
    if (!memMgr.flushCpuCache(memId)) {
        if (!clearCursorRange()) {
            memMgr.abandonAndPinAll();
        } else {
            memMgr.release(memId);
        }
        return false;
    }

    fCursorMemId      = memId;
    fCursorGgttEntry  = baseEntry;
    fCursorGgttOffset = baseEntry << IntelXe::kGgttPageShift;
    fCursorPages      = kCursorPages;
    fCursorMaxDim     = chosenDim;
    fCursorCtlMode    = IntelXe::Regs::kCurCtlMode64x64Argb;
    fHwCursorReady    = true;
    fCursorVisible    = false;

    setProperty("IntelXeFB-HwCursorReady", kOSBooleanTrue);
    setProperty("IntelXeFB-CursorMaxDim", fCursorMaxDim, 32);
    setProperty("IntelXeFB-CursorGgttOffset", static_cast<uint64_t>(fCursorGgttOffset), 64);
    XE_FB_LOG("Hardware cursor ready: maxDim=%ux%u GGTT=0x%08x", fCursorMaxDim, fCursorMaxDim, fCursorGgttOffset);
    return true;
}

void IntelXeFramebuffer::teardownHardwareCursor() {
    if (!fHwCursorReady) {
        return;
    }

    bool cleanupOk = (fProvider != nullptr);
    if (fCursorVisible) {
        uint32_t ctl = 0;
        cleanupOk = cleanupOk && fProvider->mmio().isWritable() &&
                    fProvider->mmio().write32(IntelXe::Regs::kCurCtlA,
                                              IntelXe::Regs::kCurCtlModeDisable) &&
                    fProvider->mmio().read32(IntelXe::Regs::kCurCtlA, ctl) &&
                    ((ctl & 0x3FU) == IntelXe::Regs::kCurCtlModeDisable);
    }

    if (cleanupOk && fCursorGgttEntry != 0 && fCursorPages > 0U) {
        auto &ggtt = fProvider->hwGgtt();
        cleanupOk = ggtt.isWritable();
        if (cleanupOk) {
            for (uint32_t i = 0; i < fCursorPages; ++i) {
                if (!ggtt.writePte(fCursorGgttEntry + i, 0ULL)) {
                    cleanupOk = false;
                }
            }
            if (!ggtt.flushTlb()) {
                cleanupOk = false;
            }
        }
    }

    if (fProvider && fCursorMemId != 0 && fProvider->gopMemMgr().isInitialized()) {
        if (cleanupOk) {
            fProvider->gopMemMgr().release(fCursorMemId);
        } else {
            XE_FB_LOG("WARNING: cursor teardown unconfirmed; pinning GPU backing memory");
            fProvider->gopMemMgr().abandonAndPinAll();
        }
    }

    fCursorMemId      = 0;
    fCursorGgttEntry  = 0;
    fCursorGgttOffset = 0;
    fCursorPages      = 0;
    fCursorMaxDim     = 64U;
    fCursorCtlMode    = IntelXe::Regs::kCurCtlMode64x64Argb;
    fHwCursorReady    = false;
    fCursorVisible    = false;
}

IOReturn IntelXeFramebuffer::setCursorImage(void *cursorImage) {
    if (!fHwCursorReady || !fProvider || fCursorMemId == 0 || !cursorImage) {
        return kIOReturnUnsupported;
    }
    const auto *obj = fProvider->gopMemMgr().getObject(fCursorMemId);
    if (!obj || !obj->cpuVirtAddr) {
        return kIOReturnNotReady;
    }

    static constexpr uint32_t kTryDims[3] = { 256U, 128U, 64U };
    static constexpr uint32_t kTryModes[3] = {
        IntelXe::Regs::kCurCtlMode256x256Argb,
        IntelXe::Regs::kCurCtlMode128x128Argb,
        IntelXe::Regs::kCurCtlMode64x64Argb,
    };

    bool converted = false;
    uint32_t matchedMode = IntelXe::Regs::kCurCtlMode64x64Argb;
    for (uint32_t idx = 0; idx < 3U; ++idx) {
        if (kTryDims[idx] > fCursorMaxDim) {
            continue;
        }
        IOHardwareCursorDescriptor desc {};
        desc.majorVersion              = kHardwareCursorDescriptorMajorVersion;
        desc.minorVersion              = kHardwareCursorDescriptorMinorVersion;
        desc.height                    = kTryDims[idx];
        desc.width                     = kTryDims[idx];
        desc.bitDepth                  = 32U;
        desc.maskBitDepth              = 0U;
        desc.numColors                 = 0U;
        desc.colorEncodings            = nullptr;
        desc.flags                     = 0U;
        desc.supportedSpecialEncodings = 0U;

        IOHardwareCursorInfo info {};
        info.majorVersion       = kHardwareCursorInfoMajorVersion;
        info.minorVersion       = kHardwareCursorInfoMinorVersion;
        info.hardwareCursorData = static_cast<UInt8 *>(obj->cpuVirtAddr);

        bzero(obj->cpuVirtAddr, static_cast<size_t>(obj->sizeBytes));
        if (convertCursorImage(cursorImage, &desc, &info)) {
            converted = true;
            matchedMode = kTryModes[idx];
            break;
        }
    }
    if (!converted) {
        return kIOReturnUnsupported;
    }
    fCursorCtlMode = matchedMode;

    fProvider->gopMemMgr().flushCpuCache(fCursorMemId);
    if (fCursorVisible && fProvider->mmio().isWritable()) {
        fProvider->mmio().write32(IntelXe::Regs::kCurCtlA, fCursorCtlMode);
        fProvider->mmio().write32(IntelXe::Regs::kCurBaseA, fCursorGgttOffset);
    }
    return kIOReturnSuccess;
}

IOReturn IntelXeFramebuffer::setCursorState(SInt32 x, SInt32 y, bool visible) {
    if (!fHwCursorReady || !fProvider || !fProvider->mmio().isWritable()) {
        return kIOReturnUnsupported;
    }
    if (!visible) {
        if (!fProvider->mmio().write32(IntelXe::Regs::kCurCtlA,
                                       IntelXe::Regs::kCurCtlModeDisable)) {
            return kIOReturnError;
        }
        uint32_t ctl = 0;
        if (!fProvider->mmio().read32(IntelXe::Regs::kCurCtlA, ctl) ||
            (ctl & 0x3FU) != IntelXe::Regs::kCurCtlModeDisable) {
            return kIOReturnError;
        }
        fCursorVisible = false;
        return kIOReturnSuccess;
    }

    uint32_t pos = 0;
    // Promote before negation: -INT32_MIN is undefined in signed 32-bit arithmetic.
    const uint32_t absX = (x < 0)
                              ? static_cast<uint32_t>(-static_cast<int64_t>(x))
                              : static_cast<uint32_t>(x);
    const uint32_t absY = (y < 0)
                              ? static_cast<uint32_t>(-static_cast<int64_t>(y))
                              : static_cast<uint32_t>(y);
    if (x < 0) {
        pos |= IntelXe::Regs::kCurPosSignBit | (absX & 0x0FFFU);
    } else {
        pos |= (absX & 0x0FFFU);
    }
    if (y < 0) {
        pos |= (IntelXe::Regs::kCurPosSignBit << 16) | ((absY & 0x0FFFU) << 16);
    } else {
        pos |= ((absY & 0x0FFFU) << 16);
    }

    if (!fProvider->mmio().write32(IntelXe::Regs::kCurPosA, pos)) {
        return kIOReturnError;
    }
    if (!fProvider->mmio().write32(IntelXe::Regs::kCurCtlA, fCursorCtlMode)) {
        return kIOReturnError;
    }
    // Once CUR_CTL is enabled, teardown must assume hardware may reference the buffer.
    fCursorVisible = true;
    if (!fProvider->mmio().write32(IntelXe::Regs::kCurBaseA, fCursorGgttOffset)) {
        return kIOReturnError;
    }
    return kIOReturnSuccess;
}
