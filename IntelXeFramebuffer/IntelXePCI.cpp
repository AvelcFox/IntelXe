#include "IntelXePCI.hpp"
#ifndef INTELXE_DIAG_ONLY
#include "IntelXeFramebuffer.hpp"
#endif
#include "IntelXeDisplayDiagnostics.hpp"
#include "IntelXePowerWell.hpp"
#include "IntelXePPS.hpp"
#include "IntelXePHY.hpp"
#include "IntelXeGT.hpp"
#include "IntelXeCommandSubmit.hpp"
#include "IntelXeRegisters.hpp"
#include "../Shared/IntelXeConstants.hpp"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <libkern/libkern.h>

#define XE_LOG(fmt, ...) IOLog("[IntelXe] " fmt "\n", ##__VA_ARGS__)

OSDefineMetaClassAndStructors(IntelXePCI, IOService)

static IntelXePCI *sSharedIntelXePCI = nullptr;

IntelXePCI *IntelXePCI::sharedInstance() {
    return sSharedIntelXePCI;
}

bool IntelXePCI::init(OSDictionary *dictionary) {
    if (!IOService::init(dictionary)) {
        return false;
    }
    XE_LOG("KEXT initialized (IntelXePCI::init)");
    return true;
}

IOService *IntelXePCI::probe(IOService *provider, SInt32 *score) {
    XE_LOG("probe() enter");

    char bootArgBuf[16] = {};
    if (PE_parse_boot_argn(IntelXe::kBootArgDisable, bootArgBuf, sizeof(bootArgBuf))) {
        XE_LOG("Disabled via boot-arg %s; aborting probe", IntelXe::kBootArgDisable);
        return nullptr;
    }

    auto *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) {
        XE_LOG("probe() failed: provider is not IOPCIDevice");
        return nullptr;
    }

    const uint16_t vendor = pci->configRead16(kIOPCIConfigVendorID);
    const uint16_t device = pci->configRead16(kIOPCIConfigDeviceID);
    if (vendor != IntelXe::kIntelVendorId || !IntelXe::isSupportedTglDeviceId(device)) {
        XE_LOG("probe() skipping non-matching PCI device %04x:%04x", vendor, device);
        return nullptr;
    }

    if (score) {
        *score = 10000;
    }
    XE_LOG("probe() matched PCI device %04x:%04x (score=10000)", vendor, device);
    return this;
}

bool IntelXePCI::start(IOService *provider) {
    XE_LOG("start() enter");

    if (!IOService::start(provider)) {
        XE_LOG("start() failed: IOService::start() returned false");
        return false;
    }

    fPciDevice = OSDynamicCast(IOPCIDevice, provider);
    if (!fPciDevice) {
        XE_LOG("start() failed: provider is not an IOPCIDevice");
        IOService::stop(provider);
        return false;
    }

    if (!fPciDevice->open(this)) {
        XE_LOG("start() failed: IOPCIDevice::open() failed");
        fPciDevice = nullptr;
        IOService::stop(provider);
        return false;
    }
    fPciOpen = true;
    sSharedIntelXePCI = this;

    // Read-only identification & BAR inspection (no MMIO writes, no GPU reset)
    if (!readGpuIdentity() || !inspectPciBars()) {
        XE_LOG("start() failed during PCI identity/BAR discovery; cleaning up");
        if (sSharedIntelXePCI == this) {
            sSharedIntelXePCI = nullptr;
        }
        fPciDevice->close(this);
        fPciOpen   = false;
        fPciDevice = nullptr;
        IOService::stop(provider);
        return false;
    }

    logStolenMemoryConfig();

    // Only enable PCI memory decoding if not already enabled by firmware
    const uint16_t pciCmd = fPciDevice->configRead16(kIOPCIConfigCommand);
    if ((pciCmd & kIOPCICommandMemorySpace) == 0) {
        XE_LOG("PCI Memory Space disabled in CMD (0x%04x); enabling", pciCmd);
        fPciDevice->setMemoryEnable(true);
    } else {
        XE_LOG("PCI Memory Space already enabled (CMD=0x%04x)", pciCmd);
    }

    // Stage 2.3 / 2.4.1: Read-only BAR0 MMIO mapping and Display/Power Diagnostics
    if (fMmio.mapBar0(fPciDevice)) {
        XE_LOG("MMIO mapping: ReadOnly (2 MB limit)");
        if (fMmio.captureDisplaySnapshot(fDeSnap)) {
            IntelXe::IntelXeMMIO::logDisplaySnapshot(fDeSnap);
            fHwSnap = IntelXe::IntelXeDisplayDiagnostics::capture(fMmio);
            IntelXe::IntelXeDisplayDiagnostics::logSnapshot(fHwSnap);

            setProperty("IntelXe-Stage", "First-Native-Runtime-Diag");
            setProperty("IntelXe-SnapshotIntegrity", static_cast<uint32_t>(fDeSnap.integrity), 8);
            setProperty("IntelXe-HwDiagIntegrity", static_cast<uint32_t>(fHwSnap.snapshotIntegrity), 8);
            setProperty("IntelXe-TRANS_CONF_A", fDeSnap.rawTransConfA, 32);
            setProperty("IntelXe-TRANS_DDI_FUNC_CTL_A", fDeSnap.rawTransDdiFuncCtlA, 32);
            setProperty("IntelXe-PLANE_CTL_A", fDeSnap.rawPlaneCtlA, 32);
            setProperty("IntelXe-PLANE_STRIDE_A", fDeSnap.rawPlaneStrideA, 32);
            setProperty("IntelXe-PLANE_SIZE_A", fDeSnap.rawPlaneSizeA, 32);
            setProperty("IntelXe-PLANE_SURF_A", fDeSnap.rawPlaneSurfA, 32);
            setProperty("IntelXe-DDI_BUF_CTL_A", fDeSnap.rawDdiBufCtlA, 32);
            if (fDeSnap.bytesPerRow.status == IntelXe::ParamStatus::Ok) {
                setProperty("IntelXe-BytesPerRow", fDeSnap.bytesPerRow.value, 32);
            }

            uint32_t dpllEn = 0, dpllCfg = 0;
            if (fMmio.read32(IntelXe::Regs::kIclDpll0Enable, dpllEn)) {
                setProperty("IntelXe-DPLL0_ENABLE", dpllEn, 32);
                XE_LOG("DPLL0_ENABLE (0x46010)=0x%08x", dpllEn);
            }
            if (fMmio.read32(IntelXe::Regs::kTglDpll0Cfgcr0, dpllCfg)) {
                setProperty("IntelXe-DPLL0_CFGCR0", dpllCfg, 32);
                XE_LOG("DPLL0_CFGCR0 (0x164284)=0x%08x", dpllCfg);
            }
            uint64_t gopPte0 = 0;
            const uint32_t gopEntry = fDeSnap.surfaceAddress.value >> 12U;
            if (fMmio.readGgttPte64(gopEntry, gopPte0)) {
                setProperty("IntelXe-GOP_PTE0", gopPte0, 64);
                XE_LOG("GGTT[0x%x] (GOP PTE0)=0x%016llx", gopEntry,
                       static_cast<unsigned long long>(gopPte0));
            }
        } else {
            XE_LOG("Display snapshot capture failed; unmapping BAR0 safely");
            fMmio.unmap();
            setProperty("IntelXe-Stage", "2.1-PCI-Discovery");
        }
    } else {
        XE_LOG("MMIO mapping failed; continuing safely without MMIO access");
        setProperty("IntelXe-Stage", "2.1-PCI-Discovery");
    }

    // Publish diagnostic properties to IORegistry
    setProperty("IntelXe-VendorID", fIdentity.vendorId, 16);
    setProperty("IntelXe-DeviceID", fIdentity.deviceId, 16);
    setProperty("IntelXe-RevisionID", fIdentity.revisionId, 8);
    setProperty("IntelXe-BAR0-Phys", fBar0.physAddr, 64);
    setProperty("IntelXe-BAR0-Size", fBar0.size, 64);
    setProperty("IntelXe-BAR2-Phys", fBar2.physAddr, 64);
    setProperty("IntelXe-BAR2-Size", fBar2.size, 64);

    setProperty("IOUserClientClass", "IntelXeUserClient");
    registerService();

    // Hardware activation policy:
    // - IntelXeDiag.kext (INTELXE_DIAG_ONLY): strictly read-only unless -intelxe_hw_scanout=1.
    // - IntelXeFramebuffer.kext: hardware scanout & GPU acceleration enabled by default,
    //   unless emergency read-only override -intelxe_ro is active.
    char roBuf[16] = {};
    const bool forceReadOnly = PE_parse_boot_argn(IntelXe::kBootArgReadOnly, roBuf, sizeof(roBuf));
    char noFbBuf[16] = {};
    const bool noFbMode = PE_parse_boot_argn(IntelXe::kBootArgNoFb, noFbBuf, sizeof(noFbBuf));
    char diagPatBuf[16] = {};
    const bool wantDiagPattern = PE_parse_boot_argn(IntelXe::kBootArgDiagPattern, diagPatBuf, sizeof(diagPatBuf));

    int hwScanoutOptIn = 0;
    const bool hasOptIn = PE_parse_boot_argn(IntelXe::kBootArgHwScanout,
                                             &hwScanoutOptIn, sizeof(hwScanoutOptIn));
#ifdef INTELXE_DIAG_ONLY
    const bool activateHw = !forceReadOnly && hasOptIn && hwScanoutOptIn == 1;
#else
    (void)hasOptIn;
    (void)hwScanoutOptIn;
    const bool activateHw = !forceReadOnly;
#endif
    setProperty("IntelXe-ReadOnlyMode", forceReadOnly);

    if (activateHw) {
        XE_LOG("Hardware path active: preparing GOP-preserving scanout and GT engines");
        fMmio.setHardwareWritesEnabled(true);
        if (fMmio.enableWritableBar0(fPciDevice)) {
            const bool auxPrereqs = fHwSnap.auxPowerWell.anyActive && fHwSnap.pps.panelPowerOn;
            fAux.attachMmio(&fMmio);
            fAux.setHardwareEnabled(true);
            fAux.setPrerequisitesVerified(auxPrereqs);

            fHwGgtt.attachMmio(&fMmio);
            fHwGgtt.setHardwareEnabled(true);
            if (fGopGgtt.initialize(IntelXe::kGgttMaxApertureBytes,
                                    32ULL * 1024ULL * 1024ULL,
                                    IntelXe::kExpectedGmadrSize, &fHwGgtt) &&
                fGopMemMgr.initialize(IntelXe::kDefaultGraphicsBudgetBytes, &fGopGgtt) &&
                fGopSurfMgr.initialize(&fGopMemMgr)) {
#ifdef INTELXE_DIAG_ONLY
                const bool drawPattern = true;
#else
                const bool drawPattern = wantDiagPattern || noFbMode;
#endif
                fGopScanoutActive = fGopScanout.activateDiagnosticScanout(
                    fMmio, fHwGgtt, fGopMemMgr, fGopSurfMgr,
                    IntelXe::IntelXeGopScanout::kDefaultSearchStartEntry,
                    IntelXe::IntelXeGopScanout::kDefaultSearchEndEntry,
                    drawPattern);
                const auto &res = fGopScanout.result();
                if (!fGopScanoutActive && fGopScanout.activeSurfaceId() != 0 && !res.resourcesFreed) {
                    XE_LOG("WARNING: GOP restore was not confirmed after failed activation; pinning scanout backing memory");
                    fGopMemMgr.abandonAndPinAll();
                    fGopSurfMgr.shutdown();
                    fGopGgtt.reset();
                }
                setProperty("IntelXe-GopScanout-Active", fGopScanoutActive);
                setProperty("IntelXe-GopScanout-GgttOffset", res.newGgttOffset, 64);
                setProperty("IntelXe-GopScanout-PostCheck", res.postCheckOk);
                setProperty("IntelXe-GGTT-Sample2000", res.ggttSample2000, 64);
                setProperty("IntelXe-GGTT-Sample4000", res.ggttSample4000, 64);
                setProperty("IntelXe-GGTT-Sample8000", res.ggttSample8000, 64);
                setProperty("IntelXe-GGTT-SampleC000", res.ggttSampleC000, 64);
                setProperty("IntelXe-GGTT-SampleF000", res.ggttSampleF000, 64);
                setProperty("IntelXe-GGTT-Sample10000", res.ggttSample10000, 64);
                setProperty("IntelXe-GGTT-InvalidRunMax", res.ggttInvalidRunMax, 32);
                setProperty("IntelXe-GGTT-SameRunMax", res.ggttSameRunMax, 32);
                setProperty("IntelXe-GGTT-SameRunPte", res.ggttSameRunPte, 64);
                setProperty("IntelXe-GGTT-ReadErrors", res.ggttReadErrors, 32);
                if (res.failureReason) {
                    setProperty("IntelXe-GopScanout-Failure", res.failureReason);
                    XE_LOG("GOP diagnostic scanout failed: %s", res.failureReason);
                } else {
                    XE_LOG("GOP diagnostic scanout active: PLANE_SURF_A=0x%llx",
                           static_cast<unsigned long long>(res.newGgttOffset));
                }
            } else {
                setProperty("IntelXe-GopScanout-Failure", "memory_or_ggtt_init_failed");
            }

            // Stage G: GT Forcewake & Read-Only Engine Discovery (RCS0 / BCS0)
            IntelXe::GtDiscoveryInfo gtInfo {};
            if (IntelXe::IntelXeGT::probeGt(fMmio, gtInfo)) {
                setProperty("IntelXe-GT-ForcewakeGtOk", gtInfo.forcewakeGtOk);
                setProperty("IntelXe-GT-ForcewakeRenderOk", gtInfo.forcewakeRenderOk);
                setProperty("IntelXe-GT-MirrorFuse3", static_cast<uint64_t>(gtInfo.mirrorFuse3), 64);
                setProperty("IntelXe-GT-CoreStatus", static_cast<uint64_t>(gtInfo.gtCoreStatus), 64);
                setProperty("IntelXe-GT-RcsClockTicking", gtInfo.rcsClockTicking);
                setProperty("IntelXe-GT-RcsTimestampDelta", static_cast<uint64_t>(gtInfo.rcsTimestampDelta), 64);
                setProperty("IntelXe-GT-BcsClockTicking", gtInfo.bcsClockTicking);
                setProperty("IntelXe-GT-BcsTimestampDelta", static_cast<uint64_t>(gtInfo.bcsTimestampDelta), 64);
                setProperty("IntelXe-GT-RcsMiMode", static_cast<uint64_t>(gtInfo.rcsMiMode), 64);
                setProperty("IntelXe-GT-RcsRingMode", static_cast<uint64_t>(gtInfo.rcsRingMode), 64);
                setProperty("IntelXe-GT-BcsMiMode", static_cast<uint64_t>(gtInfo.bcsMiMode), 64);
                setProperty("IntelXe-GT-BcsRingMode", static_cast<uint64_t>(gtInfo.bcsRingMode), 64);
                setProperty("IntelXe-GT-BcsIdle", gtInfo.bcsIdle);
                setProperty("IntelXe-GT-BcsExeclists", gtInfo.bcsExeclistsMode);
                XE_LOG("Stage G GT probe: fwGt=%d fwRender=%d fuse3=0x%08x rcsDelta=%u bcsDelta=%u bcsMode=0x%08x",
                       gtInfo.forcewakeGtOk, gtInfo.forcewakeRenderOk, gtInfo.mirrorFuse3,
                       gtInfo.rcsTimestampDelta, gtInfo.bcsTimestampDelta, gtInfo.bcsRingMode);

                // Stage H: Persistent BCS0 Execlists GPU Context + initial 2D blit smoke test
                if (gtInfo.forcewakeGtOk && gtInfo.bcsIdle && fGopScanoutActive && fGopMemMgr.isInitialized()) {
                    const uint32_t cmdBaseEntry =
                        (fGopScanout.result().ggttStartEntry + fGopScanout.result().ggttPageCount + 16U) & ~3U;
                    const IntelXe::SurfaceDesc *gopSurf = fGopSurfMgr.getSurface(fGopScanout.activeSurfaceId());
                    const uint32_t fbStride   = gopSurf ? gopSurf->layout.strideBytes : 7680U;
                    const uint32_t fbMemObjId = gopSurf ? gopSurf->memoryObjectId : 0U;
                    const uint32_t fbPages    = fGopScanout.result().ggttPageCount;
                    const uint32_t frontOff   = static_cast<uint32_t>(fGopScanout.result().newGgttOffset);
                    IntelXe::BcsSubmitResult cmdRes {};
                    bool cmdOk = false;
                    if (fBcsCtx.initialize(&fMmio, &fHwGgtt, &fGopMemMgr, cmdBaseEntry,
                                           frontOff, fbMemObjId, fbPages, fbStride)) {
                        cmdOk = fBcsCtx.submitBlitBatch(nullptr, 0U, false, &cmdRes);

                        // Stage H.5: 3D Render Engine (RCS0) Execlists LRCA smoke test
                        IntelXe::RcsSubmitResult rcsRes {};
                        const bool rcsOk = fBcsCtx.runRcsSmokeTest(rcsRes);
                        setProperty("IntelXe-Rcs-FenceOk", rcsOk);
                        setProperty("IntelXe-Rcs-Submitted", rcsRes.submitted);
                        setProperty("IntelXe-Rcs-HeadAdvanced", rcsRes.headAdvanced);
                        setProperty("IntelXe-Rcs-HeadAfter", static_cast<uint64_t>(rcsRes.headAfter), 64);
                        setProperty("IntelXe-Rcs-RingModeAfter", static_cast<uint64_t>(rcsRes.ringModeAfter), 64);
                        setProperty("IntelXe-Rcs-Scratch0", static_cast<uint64_t>(rcsRes.scratch0), 64);
                        setProperty("IntelXe-Rcs-Scratch1", static_cast<uint64_t>(rcsRes.scratch1), 64);
                        if (rcsRes.failureReason) {
                            setProperty("IntelXe-Rcs-Failure", rcsRes.failureReason);
                        }
                    } else {
                        cmdRes.failureReason = "ctx_init_failed";
                    }
                    setProperty("IntelXe-Cmd-FenceOk", cmdOk);
                    setProperty("IntelXe-Cmd-DoubleBuffered", fBcsCtx.isDoubleBuffered());
                    setProperty("IntelXe-Cmd-PpgttMapped", cmdRes.ppgttMapped);
                    setProperty("IntelXe-Cmd-Submitted", cmdRes.submitted);
                    setProperty("IntelXe-Cmd-HeadAdvanced", cmdRes.headAdvanced);
                    setProperty("IntelXe-Cmd-TailWritten", static_cast<uint64_t>(cmdRes.tailWritten), 64);
                    setProperty("IntelXe-Cmd-HeadAfter", static_cast<uint64_t>(cmdRes.headAfter), 64);
                    setProperty("IntelXe-Cmd-BcsActhd", static_cast<uint64_t>(cmdRes.bcsActhd), 64);
                    setProperty("IntelXe-Cmd-BcsCtlAfter", static_cast<uint64_t>(cmdRes.bcsCtlAfter), 64);
                    setProperty("IntelXe-Cmd-RingModeAfter", static_cast<uint64_t>(cmdRes.ringModeAfter), 64);
                    setProperty("IntelXe-Cmd-ExeclistStatLo", static_cast<uint64_t>(cmdRes.execlistStatLo), 64);
                    setProperty("IntelXe-Cmd-ExeclistStatHi", static_cast<uint64_t>(cmdRes.execlistStatHi), 64);
                    setProperty("IntelXe-Cmd-Scratch0", static_cast<uint64_t>(cmdRes.scratch0), 64);
                    setProperty("IntelXe-Cmd-Scratch1", static_cast<uint64_t>(cmdRes.scratch1), 64);
                    if (cmdRes.failureReason) {
                        setProperty("IntelXe-Cmd-Failure", cmdRes.failureReason);
                    }
                    XE_LOG("Stage H BCS0 submit: ok=%d head=0x%x/0x%x s0=0x%08x s1=0x%08x acthd=0x%08x",
                           cmdOk, cmdRes.headAfter, cmdRes.tailWritten,
                           cmdRes.scratch0, cmdRes.scratch1, cmdRes.bcsActhd);
                }
            } else {
                setProperty("IntelXe-GT-ForcewakeGtOk", false);
                setProperty("IntelXe-GT-ForcewakeRenderOk", false);
                XE_LOG("Stage G GT probe: Forcewake failed");
            }
            if (fGopScanoutActive) {
#ifdef INTELXE_DIAG_ONLY
                IOSleep(3000);
                setScanoutVisible(false);
                XE_LOG("Diagnostic test pattern auto-restored to macOS desktop after 3s");
#else
                if (noFbMode && wantDiagPattern) {
                    IOSleep(3000);
                }
                // Restore GOP scanout immediately so XNU verbose boot console stays live;
                // IntelXeFramebuffer switches PLANE_SURF_A to our backing once WindowServer sets mode.
                setScanoutVisible(false);
                XE_LOG("Restored GOP scanout during boot; IntelXe scanout armed at GGTT 0x%llx",
                       static_cast<unsigned long long>(fGopScanout.result().newGgttOffset));
#endif
            } else {
                // Initialization can fail after one or more managers have already
                // become live. No scanout is active, so release them now while the
                // MMIO/GGTT backend is still available; stop() only owns the active
                // scanout teardown path.
                fGopSurfMgr.shutdown();
                fGopMemMgr.shutdown();
                fGopGgtt.reset();
            }
        } else {
            setProperty("IntelXe-GopScanout-Failure", "rw_bar0_map_failed");
        }
    } else {
        setProperty("IntelXe-GopScanout-Active", false);
    }

#ifndef INTELXE_DIAG_ONLY
    publishFramebufferChild();
#endif

    XE_LOG("AUX transport: %s", fAux.isHardwareActive() ? "Enabled" : "Disabled");
    XE_LOG("start() completed successfully (diagnostics ready)");
    return true;
}

bool IntelXePCI::wakeDisplayIfNeeded() {
    if (!fMmio.isWritable()) {
        return false;
    }
    if (!IntelXe::IntelXePowerWell::requestAuxAndDdiPowerWells(fMmio)) {
        XE_LOG("wakeDisplayIfNeeded: PowerWell request failed");
        return false;
    }
    if (!IntelXe::IntelXePPS::ensurePanelPowerOn(fMmio)) {
        XE_LOG("wakeDisplayIfNeeded: PPS panel power-on failed");
        return false;
    }
    fAux.attachMmio(&fMmio);
    fAux.setHardwareEnabled(true);
    fAux.setPrerequisitesVerified(true);
    fHwSnap = IntelXe::IntelXeDisplayDiagnostics::capture(fMmio);
    if (!IntelXe::IntelXePHY::ensureEdpLinkActive(fMmio, fAux, fHwSnap)) {
        XE_LOG("wakeDisplayIfNeeded: eDP link training / DDI enable failed");
        return false;
    }
    return true;
}

#ifndef INTELXE_DIAG_ONLY
void IntelXePCI::publishFramebufferChild() {
    char noFbBuf[16] = {};
    if (PE_parse_boot_argn(IntelXe::kBootArgNoFb, noFbBuf, sizeof(noFbBuf))) {
        XE_LOG("Framebuffer disabled via boot-arg %s", IntelXe::kBootArgNoFb);
        return;
    }

    auto *fb = OSTypeAlloc(IntelXeFramebuffer);
    if (!fb) {
        XE_LOG("Failed to allocate IntelXeFramebuffer");
        return;
    }
    if (!fb->init()) {
        XE_LOG("IntelXeFramebuffer::init() failed");
        fb->release();
        return;
    }
    if (!fb->attach(this)) {
        XE_LOG("IntelXeFramebuffer::attach() failed");
        fb->release();
        return;
    }
    if (!fb->start(this)) {
        XE_LOG("IntelXeFramebuffer::start() failed");
        fb->detach(this);
        fb->release();
        return;
    }
    fb->registerService();
    fFramebuffer = fb;
    XE_LOG("IntelXeFramebuffer child service registered");
}
#endif

bool IntelXePCI::submitUserBlitBatch(const IntelXe::XeBlitRect *rects, uint32_t count, bool flipAfterSubmit) {
    if (!fBcsCtx.isInitialized()) {
        return false;
    }
    return fBcsCtx.submitBlitBatch(rects, count, flipAfterSubmit, nullptr);
}

bool IntelXePCI::submitUserBcsCommandBatch(const uint32_t *dwords, uint32_t count) {
    if (!fBcsCtx.isInitialized() || !dwords || count == 0) {
        return false;
    }
    return fBcsCtx.submitBcsCommandBatch(dwords, count, nullptr);
}

bool IntelXePCI::submitUserRcsBatch(const uint32_t *dwords, uint32_t count) {
    if (!fBcsCtx.isInitialized() || !dwords || count == 0) {
        return false;
    }
    return fBcsCtx.submitRcsBatch(dwords, count, nullptr);
}

bool IntelXePCI::submitUserRcsTransaction(const IntelXe::RcsTransactionInput &tx,
                                          IntelXe::RcsSubmitResult &outResult) {
    if (!fBcsCtx.isInitialized()) {
        return false;
    }
    return fBcsCtx.submitRcsTransaction(tx, &outResult);
}

bool IntelXePCI::uploadUserRcsState(uint32_t byteOffset, const void *data, uint32_t byteSize) {
    if (!fBcsCtx.isInitialized() || !data || byteSize == 0) {
        return false;
    }
    return fBcsCtx.uploadRcsStateHeap(byteOffset, data, byteSize);
}

bool IntelXePCI::mapUserSurfacePages(const uint64_t *physAddrs, uint32_t pageCount,
                                     uint32_t &outSlot, uint64_t &outGpuVa,
                                     IntelXe::PpgttCachePolicy policy) {
    if (!fBcsCtx.isInitialized()) {
        return false;
    }
    return fBcsCtx.mapUserSurfacePages(physAddrs, pageCount, outSlot, outGpuVa, policy);
}

bool IntelXePCI::unmapUserSurface(uint32_t slot) {
    if (!fBcsCtx.isInitialized()) {
        return false;
    }
    return fBcsCtx.unmapUserSurface(slot);
}

bool IntelXePCI::setScanoutVisible(bool showGpuSurface) {
    if (!fGopScanoutActive || !fMmio.isWritable()) {
        return false;
    }
    const uint32_t activeOff = fBcsCtx.isInitialized()
        ? fBcsCtx.activeScanoutGgttOffset()
        : static_cast<uint32_t>(fGopScanout.result().newGgttOffset);
    const uint32_t target = showGpuSurface
        ? (activeOff & IntelXe::Regs::kPlaneSurfAddrMask)
        : fGopScanout.savedState().planeSurfA;
    return fMmio.write32(IntelXe::Regs::kPlaneSurfA, target);
}

void IntelXePCI::stop(IOService *provider) {
    XE_LOG("stop() enter; releasing MMIO and PCI resources");
    if (sSharedIntelXePCI == this) {
        sSharedIntelXePCI = nullptr;
    }
    fBcsCtx.shutdown();
    if (fGopScanoutActive) {
        if (fGopScanout.restoreAndCleanup(fMmio, fHwGgtt, fGopSurfMgr)) {
            fGopSurfMgr.shutdown();
            fGopMemMgr.shutdown();
            fGopGgtt.reset();
        } else {
            XE_LOG("WARNING: PLANE_SURF_A restore unconfirmed; pinning backing descriptors and abandoning GGTT bookkeeping");
            fGopMemMgr.abandonAndPinAll();
            fGopSurfMgr.shutdown();
            fGopGgtt.reset();
        }
        fGopScanoutActive = false;
    }
    fAux.setHardwareEnabled(false);
    fAux.setPrerequisitesVerified(false);
    fAux.attachMmio(nullptr);
    fHwGgtt.setHardwareEnabled(false);
    fMmio.setHardwareWritesEnabled(false);
#ifndef INTELXE_DIAG_ONLY
    if (fFramebuffer) {
        fFramebuffer->stop(this);
        fFramebuffer->detach(this);
        fFramebuffer->release();
        fFramebuffer = nullptr;
    }
#endif
    fMmio.unmap();
    if (fPciDevice) {
        if (fPciOpen) {
            fPciDevice->close(this);
            fPciOpen = false;
        }
        fPciDevice = nullptr;
    }
    IOService::stop(provider);
}

void IntelXePCI::free() {
    XE_LOG("free() enter");
    IOService::free();
}

bool IntelXePCI::readGpuIdentity() {
    fIdentity.vendorId          = fPciDevice->configRead16(kIOPCIConfigVendorID);
    fIdentity.deviceId          = fPciDevice->configRead16(kIOPCIConfigDeviceID);
    fIdentity.revisionId        = fPciDevice->configRead8(kIOPCIConfigRevisionID);
    fIdentity.subsystemVendorId = fPciDevice->configRead16(kIOPCIConfigSubSystemVendorID);
    fIdentity.subsystemDeviceId = fPciDevice->configRead16(kIOPCIConfigSubSystemID);
    fIdentity.classCode         = fPciDevice->configRead32(kIOPCIConfigRevisionID) >> 8;

    XE_LOG("PCI device matched: %04x:%04x (rev %02x) Subsys %04x:%04x Class %06x",
           fIdentity.vendorId,
           fIdentity.deviceId,
           fIdentity.revisionId,
           fIdentity.subsystemVendorId,
           fIdentity.subsystemDeviceId,
           fIdentity.classCode);

    return (fIdentity.vendorId == IntelXe::kIntelVendorId &&
            IntelXe::isSupportedTglDeviceId(fIdentity.deviceId));
}

bool IntelXePCI::inspectPciBars() {
    IODeviceMemory *bar0Mem = fPciDevice->getDeviceMemoryWithRegister(IntelXe::kPciBar0Offset);
    if (!bar0Mem) {
        XE_LOG("BAR0 (GTTMMADR, 0x10) not present!");
        return false;
    }
    fBar0.physAddr = bar0Mem->getPhysicalAddress();
    fBar0.size     = bar0Mem->getLength();
    fBar0.present  = true;

    IODeviceMemory *bar2Mem = fPciDevice->getDeviceMemoryWithRegister(IntelXe::kPciBar2Offset);
    if (!bar2Mem) {
        XE_LOG("BAR2 (GMADR, 0x18) not present!");
        return false;
    }
    fBar2.physAddr = bar2Mem->getPhysicalAddress();
    fBar2.size     = bar2Mem->getLength();
    fBar2.present  = true;

    XE_LOG("BAR0 (GTTMMADR): phys=0x%llx size=0x%llx (%llu MB)",
           static_cast<unsigned long long>(fBar0.physAddr),
           static_cast<unsigned long long>(fBar0.size),
           static_cast<unsigned long long>(fBar0.size >> 20));
    XE_LOG("BAR2 (GMADR):    phys=0x%llx size=0x%llx (%llu MB)",
           static_cast<unsigned long long>(fBar2.physAddr),
           static_cast<unsigned long long>(fBar2.size),
           static_cast<unsigned long long>(fBar2.size >> 20));

    if (fBar0.size != IntelXe::kExpectedGttmmadrSize) {
        XE_LOG("WARNING: Unexpected BAR0 size (expected %llu MB)",
               static_cast<unsigned long long>(IntelXe::kExpectedGttmmadrSize >> 20));
    }
    return true;
}

void IntelXePCI::logStolenMemoryConfig() {
    const uint16_t ggc  = fPciDevice->configRead16(IntelXe::kPciRegGgc);
    const uint32_t bdsm = fPciDevice->configRead32(IntelXe::kPciRegBdsm);
    const uint32_t bdsmBase = bdsm & 0xFFF00000U;
    XE_LOG("PCI GGC (0x50)=0x%04x, BDSM (0x5C)=0x%08x (Stolen Base=0x%08x)",
           ggc, bdsm, bdsmBase);
}
