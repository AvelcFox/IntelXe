#include "IntelXeFramebuffer.hpp"
#include "IntelXePCI.hpp"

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

    // Attempt EDID via backend (returns AuxStatus::Disabled for Software/read-only stage)
    const IntelXe::AuxStatus auxSt = fSoftBackend.readEdidBlock(0, fEdidBlock0);
    if (auxSt == IntelXe::AuxStatus::Ok &&
        fEngine.configureFromEdid(fEdidBlock0, sizeof(fEdidBlock0))) {
        fHasEdid = true;
        XE_FB_LOG("enableController(): Configured mode table from EDID");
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

    const IntelXe::DisplayModeDesc *active = fEngine.activeMode();
    if (!active) {
        fSoftBackend.shutdown();
        return kIOReturnError;
    }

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
        setProperty("IntelXeFB-GopPhys", gopSurf->cpuPhysAddr, 64);
        setProperty("IntelXeFB-BytesPerRow", gopSurf->layout.strideBytes, 32);
    } else {
        fUseGopScanoutBacking = false;
        setProperty("IntelXeFB-Backend", "SoftwareBuffer");
        setProperty("IntelXeFB-BytesPerRow", fSoftBackend.memory().layout().bytesPerRow, 32);
    }
    setProperty("IntelXeFB-Width", active->width, 32);
    setProperty("IntelXeFB-Height", active->height, 32);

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
        return IODeviceMemory::withRange(
            apPhys,
            static_cast<IOPhysicalLength>(gopSurf->layout.surfaceSizeBytes));
    }
    return fSoftBackend.memory().createApertureDeviceMemory();
}

IODeviceMemory *IntelXeFramebuffer::getVRAMRange(void) {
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
    if (!fSoftBackend.configureMode(*m)) {
        return kIOReturnNoMemory;
    }
    fEngine.selectMode(m->modeId);
    return kIOReturnSuccess;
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

IOReturn IntelXeFramebuffer::getAttribute(IOSelect attribute, uintptr_t *value) {
    if (!value) {
        return kIOReturnBadArgument;
    }
    switch (attribute) {
        case kIOHardwareCursorAttribute:
            *value = 0; // Software cursor only
            return kIOReturnSuccess;
        case kIOPowerAttribute:
            *value = fPowerState;
            return kIOReturnSuccess;
        default:
            return IOFramebuffer::getAttribute(attribute, value);
    }
}

IOReturn IntelXeFramebuffer::setAttribute(IOSelect attribute, uintptr_t value) {
    if (attribute == kIOPowerAttribute) {
        const UInt32 newState = static_cast<UInt32>(value);
        if (newState == 0 && fPowerState != 0) {
            handleEvent(kIOFBNotifyWillPowerOff, nullptr);
        } else if (newState != 0 && fPowerState == 0) {
            handleEvent(kIOFBNotifyDidPowerOn, nullptr);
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
    return IOFramebuffer::getAttributeForConnection(connectIndex, attribute, value);
}

IOReturn IntelXeFramebuffer::setAttributeForConnection(IOIndex connectIndex, IOSelect attribute,
                                                       uintptr_t value) {
    if (connectIndex != 0) {
        return kIOReturnBadArgument;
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
        return kIOReturnSuccess;
    }
    if (interruptRef == &fHpdIrq && fHpdIrq.inUse) {
        fHpdIrq.enabled = (state != 0);
        return kIOReturnSuccess;
    }
    return kIOReturnBadArgument;
}
