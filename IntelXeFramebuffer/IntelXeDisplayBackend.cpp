#include "IntelXeDisplayBackend.hpp"

namespace IntelXe {

// --- SoftwareDisplayBackend ---

bool SoftwareDisplayBackend::initialize(const DisplayEngineSnapshot &,
                                        const DisplayHardwareSnapshot &) {
    fInitialized = true;
    return true;
}

void SoftwareDisplayBackend::shutdown() {
#ifdef KERNEL
    fMem.release();
#endif
    fSimLayout   = {};
    fInitialized = false;
}

bool SoftwareDisplayBackend::configureMode(const DisplayModeDesc &mode) {
    if (!fInitialized || mode.width == 0 || mode.height == 0) {
        return false;
    }
    if (fSimulateAllocFailure) {
        return false;
    }

#ifdef KERNEL
    return fMem.allocateSoftwareBuffer(mode.width, mode.height, 4U);
#else
    return IntelXeFramebufferMemory::computeLayout(
        mode.width, mode.height, 4U, kGen12StrideAlign, fSimLayout);
#endif
}

AuxStatus SoftwareDisplayBackend::readEdidBlock(uint8_t, uint8_t[kEdidBlockSize]) {
    // Software backend has no physical DDC/AUX hardware
    return AuxStatus::Disabled;
}

// --- IntelXeHardwareDisplayBackend (Read-Only / Disabled for mutations) ---

bool IntelXeHardwareDisplayBackend::initialize(const DisplayEngineSnapshot &deSnap,
                                               const DisplayHardwareSnapshot &hwSnap) {
    fDeSnap = deSnap;
    fHwSnap = hwSnap;
    fPrereqsValid = (deSnap.integrity == SnapshotIntegrity::Valid) &&
                    (hwSnap.auxPowerWell.anyActive) &&
                    (hwSnap.ddiPowerWell.anyActive) &&
                    (hwSnap.pps.panelPowerOn);
    return (deSnap.integrity != SnapshotIntegrity::Unavailable);
}

void IntelXeHardwareDisplayBackend::shutdown() {
    fDeSnap       = {};
    fHwSnap       = {};
    fGgtt         = nullptr;
    fMemMgr       = nullptr;
    fSurfMgr      = nullptr;
    fPrereqsValid = false;
}

void IntelXeHardwareDisplayBackend::attachMemorySubsystems(IntelXeGGTT *ggtt,
                                                           IntelXeMemoryManager *memMgr,
                                                           IntelXeSurfaceManager *surfMgr) {
    fGgtt    = ggtt;
    fMemMgr  = memMgr;
    fSurfMgr = surfMgr;
}

bool IntelXeHardwareDisplayBackend::prepareScanoutSurface(uint32_t surfaceId,
                                                          ScanoutValidationResult &outResult) const {
    outResult = {};
    if (!fSurfMgr || !fSurfMgr->isInitialized()) {
        outResult.reason = "hardware_backend_no_surface_manager";
        return false;
    }
    outResult = fSurfMgr->validateForScanout(surfaceId);
    return outResult.eligible;
}

bool IntelXeHardwareDisplayBackend::configureMode(const DisplayModeDesc &) {
    // Hardware modesetting (Pipe/Plane/Transcoder/DPLL writes) is disabled by safety policy.
    return false;
}

AuxStatus IntelXeHardwareDisplayBackend::readEdidBlock(uint8_t, uint8_t outBlock[kEdidBlockSize]) {
    if (!outBlock) {
        return AuxStatus::InvalidArg;
    }
    AuxReply reply {};
    const AuxRequest probeReq = I2cOverAux::buildZeroLengthStop();
    // Always returns AuxStatus::Disabled while hardware AUX is locked
    return fAux.performTransaction(probeReq, reply);
}

} // namespace IntelXe
