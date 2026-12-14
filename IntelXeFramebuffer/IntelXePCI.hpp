#pragma once

#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "../Shared/IntelXeTypes.hpp"
#include "IntelXeMMIO.hpp"
#include "IntelXeAUX.hpp"
#include "IntelXeDisplayDiagnostics.hpp"
#include "IntelXeGopScanout.hpp"
#include "IntelXeCommandSubmit.hpp"

#ifndef INTELXE_DIAG_ONLY
class IntelXeFramebuffer;
#endif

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
    bool isGopScanoutActive() const { return fGopScanoutActive; }
    uint64_t bar2PhysAddr() const { return fBar2.physAddr; }
    uint64_t bar2Size() const { return fBar2.size; }
    uint64_t gopScanoutGgttOffset() const {
        return fGopScanoutActive ? fGopScanout.result().newGgttOffset : IntelXe::kInvalidGgttOffset;
    }
    uint32_t gopScanoutStartEntry() const {
        return fGopScanoutActive ? fGopScanout.result().ggttStartEntry : 0U;
    }
    uint32_t gopScanoutPageCount() const {
        return fGopScanoutActive ? fGopScanout.result().ggttPageCount : 0U;
    }
    const IntelXe::SurfaceDesc *gopScanoutSurface() const {
        return fGopScanoutActive ? fGopSurfMgr.getSurface(fGopScanout.activeSurfaceId()) : nullptr;
    }
    IntelXe::IntelXeMMIO &mmio() { return fMmio; }
    IntelXe::IAuxTransport *auxTransport() { return fAux.isHardwareActive() ? &fAux : nullptr; }
    IntelXe::IntelXeHardwareGgttBackend &hwGgtt() { return fHwGgtt; }
    IntelXe::IntelXeMemoryManager &gopMemMgr() { return fGopMemMgr; }
    IntelXe::IntelXeCommandSubmit &commandSubmit() { return fBcsCtx; }

    static IntelXePCI *sharedInstance();

    bool submitUserBlitBatch(const IntelXe::XeBlitRect *rects, uint32_t count, bool flipAfterSubmit = false);
    bool submitUserBcsCommandBatch(const uint32_t *dwords, uint32_t count);
    bool submitUserRcsBatch(const uint32_t *dwords, uint32_t count);
    bool submitUserRcsTransaction(const IntelXe::RcsTransactionInput &tx, IntelXe::RcsSubmitResult &outResult);
    bool uploadUserRcsState(uint32_t byteOffset, const void *data, uint32_t byteSize);
    bool mapUserSurfacePages(const uint64_t *physAddrs, uint32_t pageCount,
                             uint32_t &outSlot, uint64_t &outGpuVa,
                             IntelXe::PpgttCachePolicy policy = IntelXe::PpgttCachePolicy::Uncached);
    bool unmapUserSurface(uint32_t slot);
    bool setScanoutVisible(bool showGpuSurface);
    bool wakeDisplayIfNeeded();
    uint64_t completedGpuSubmits() const { return fBcsCtx.completedSubmits(); }
    uint64_t completedRcsSubmits() const { return fBcsCtx.completedRcsSubmits(); }
    uint64_t rcsStateHeapPpgttVa() const { return fBcsCtx.rcsStateHeapPpgttVa(); }
    uint32_t rcsStateHeapSize() const { return fBcsCtx.rcsStateHeapSize(); }
    uint64_t arenaBasePpgttVa() const { return fBcsCtx.arenaBasePpgttVa(); }
    uint64_t frontFbPpgttVa() const { return fBcsCtx.frontFbPpgttVa(); }
    uint64_t backFbPpgttVa() const { return fBcsCtx.backFbPpgttVa(); }

private:
    IOPCIDevice *fPciDevice = nullptr;
    bool         fPciOpen   = false;
    IntelXe::GpuIdentity             fIdentity {};
    IntelXe::PciResourceInfo         fBar0 {};
    IntelXe::PciResourceInfo         fBar2 {};
    IntelXe::IntelXeMMIO             fMmio {};
    IntelXe::IntelXeAUX              fAux {};
    IntelXe::DisplayEngineSnapshot     fDeSnap {};
    IntelXe::DisplayHardwareSnapshot   fHwSnap {};
    IntelXe::IntelXeHardwareGgttBackend fHwGgtt {};
    IntelXe::IntelXeGGTT               fGopGgtt {};
    IntelXe::IntelXeMemoryManager      fGopMemMgr {};
    IntelXe::IntelXeSurfaceManager     fGopSurfMgr {};
    IntelXe::IntelXeGopScanout         fGopScanout {};
    IntelXe::IntelXeCommandSubmit      fBcsCtx {};
    bool                               fGopScanoutActive = false;
#ifndef INTELXE_DIAG_ONLY
    IntelXeFramebuffer              *fFramebuffer = nullptr;
#endif

    bool readGpuIdentity();
    bool inspectPciBars();
    void logStolenMemoryConfig();
#ifndef INTELXE_DIAG_ONLY
    void publishFramebufferChild();
#endif
};
