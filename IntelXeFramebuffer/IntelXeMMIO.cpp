#include "IntelXeMMIO.hpp"
#include "IntelXeRegisters.hpp"
#include "../Shared/IntelXeConstants.hpp"

#include <IOKit/IOLib.h>

#define XE_MMIO_LOG(fmt, ...) IOLog("[IntelXe] " fmt "\n", ##__VA_ARGS__)

namespace IntelXe {

namespace {

const char *statusStr(ParamStatus s) {
    switch (s) {
        case ParamStatus::Ok:           return "ok";
        case ParamStatus::Unavailable:  return "unavailable";
        case ParamStatus::Unconfirmed:  return "unconfirmed";
        case ParamStatus::Suspicious:   return "suspicious";
        case ParamStatus::Inconsistent: return "inconsistent";
    }
    return "unknown";
}

const char *integrityStr(SnapshotIntegrity i) {
    switch (i) {
        case SnapshotIntegrity::Valid:        return "Valid";
        case SnapshotIntegrity::Partial:      return "Partial";
        case SnapshotIntegrity::Inconsistent: return "Inconsistent";
        case SnapshotIntegrity::Unavailable:  return "Unavailable";
    }
    return "Unknown";
}

} // namespace

IntelXeMMIO::~IntelXeMMIO() {
    unmap();
}

bool IntelXeMMIO::mapBar0(IOPCIDevice *pciDevice) {
    if (!pciDevice) {
        XE_MMIO_LOG("Invalid IOPCIDevice pointer");
        return false;
    }

    if (fBar0Map) {
        XE_MMIO_LOG("BAR0 already mapped");
        return true;
    }

    // Always map BAR0 read-only at MMU page level (kIOMapInhibitCache | kIOMapReadOnly).
    // Writable access requires a separate explicit opt-in via enableWritableBar0().
    IOMemoryMap *map = pciDevice->mapDeviceMemoryWithRegister(
        IntelXe::kPciBar0Offset, kIOMapInhibitCache | kIOMapReadOnly);
    if (!map) {
        XE_MMIO_LOG("Failed to map BAR0 (0x%02x)", IntelXe::kPciBar0Offset);
        return false;
    }

    const IOVirtualAddress vaddr = map->getVirtualAddress();
    const IOByteCount len = map->getLength();

    if (vaddr == 0 || len < IntelXe::kMmioRegionSize) {
        XE_MMIO_LOG("Invalid BAR0 mapping: vaddr=0x%llx len=0x%llx (need >= 0x%llx)",
                    static_cast<unsigned long long>(vaddr),
                    static_cast<unsigned long long>(len),
                    static_cast<unsigned long long>(IntelXe::kMmioRegionSize));
        map->release();
        return false;
    }

    fBar0Map      = map;
    fMmioBase     = static_cast<uintptr_t>(vaddr);
    fMappedLength = static_cast<uint64_t>(len);
    // Tiger Lake PRM: GTTMMADR 0..2 MB is MMIO, 2..8 MB is Reserved, 8..16 MB is GGTT.
    fMmioLimit    = IntelXe::kMmioRegionSize;

    XE_MMIO_LOG("BAR0 mapped read-only: vaddr=0x%llx totalLen=0x%llx mmioLimit=0x%llx (2 MB)",
                static_cast<unsigned long long>(fMmioBase),
                static_cast<unsigned long long>(fMappedLength),
                static_cast<unsigned long long>(fMmioLimit));
    return true;
}

bool IntelXeMMIO::enableWritableBar0(IOPCIDevice *pciDevice) {
    if (!pciDevice || !fWritesEnabled) {
        return false;
    }
    if (fBar0RwMap) {
        return true;
    }
    IOMemoryMap *rwMap = pciDevice->mapDeviceMemoryWithRegister(
        IntelXe::kPciBar0Offset, kIOMapInhibitCache);
    if (!rwMap) {
        XE_MMIO_LOG("Failed to create opt-in RW BAR0 mapping");
        return false;
    }
    const IOVirtualAddress vaddr = rwMap->getVirtualAddress();
    const IOByteCount len = rwMap->getLength();
    if (vaddr == 0 || len < IntelXe::kMmioRegionSize) {
        rwMap->release();
        return false;
    }
    fBar0RwMap      = rwMap;
    fMmioRwBase     = static_cast<uintptr_t>(vaddr);
    fRwMappedLength = static_cast<uint64_t>(len);
    fMappedWritable = true;
    XE_MMIO_LOG("Opt-in RW BAR0 mapping enabled: vaddr=0x%llx",
                static_cast<unsigned long long>(fMmioRwBase));
    return true;
}

void IntelXeMMIO::unmap() {
    if (fBar0RwMap) {
        fBar0RwMap->release();
        fBar0RwMap = nullptr;
    }
    fMmioRwBase     = 0;
    fRwMappedLength = 0;
    fMappedWritable = false;
    if (fBar0Map) {
        fBar0Map->release();
        fBar0Map = nullptr;
    }
    fMmioBase     = 0;
    fMappedLength = 0;
    fMmioLimit    = 0;
}

bool IntelXeMMIO::isAllowedReadOnlyDisplayReg(uint32_t offset) {
    switch (offset) {
        case Regs::kTransConfA:
        case Regs::kTransDdiFuncCtlA:
        case Regs::kPlaneCtlA:
        case Regs::kPlaneStrideA:
        case Regs::kPlaneSizeA:
        case Regs::kPlaneSurfA:
        case Regs::kPlaneSurfLiveA:
        case Regs::kDdiBufCtlA:
        // Stage 2.4.1 Read-Only Power & AUX Prerequisites
        case Regs::kPwrWellCtlBios:
        case Regs::kPwrWellCtlDriver:
        case Regs::kIclPwrWellCtlAux1:
        case Regs::kIclPwrWellCtlAux2:
        case Regs::kIclPwrWellCtlDdi1:
        case Regs::kIclPwrWellCtlDdi2:
        case Regs::kPchPpStatus:
        case Regs::kPchPpControl:
        case Regs::kCdclkCtl:
        case Regs::kDcStateEn:
        case Regs::kEdpPsrCtlA:
        case Regs::kEdpPsr2CtlA:
        case Regs::kDdiAuxCtlA:
        case Regs::kDdiAuxDataA0:
        case 0x64018U:
        case 0x6401CU:
        case 0x64020U:
        case Regs::kDdiAuxDataA4:
        case Regs::kTransHTotalA:
        case Regs::kTransHBlankA:
        case Regs::kTransHSyncA:
        case Regs::kTransVTotalA:
        case Regs::kTransVBlankA:
        case Regs::kTransVSyncA:
        case Regs::kPipeSrcSzA:
        case Regs::kPipeDslA:
        case Regs::kPipeFrmCountA:
        case Regs::kPsCtl1A:
        case Regs::kPsWinPos1A:
        case Regs::kPsWinSz1A:
        case Regs::kIclDpll0Enable:
        case Regs::kTglDpll0Cfgcr0:
        case Regs::kGfxFlshCntlGen6:
        case Regs::kGen12GfxTlbInvCr:
        case Regs::kGen12BltTlbInvCr:
        case 0x002300U: // IA_VERTICES_COUNT
        case 0x002310U: // IA_PRIMITIVES_COUNT
        case 0x002320U: // VS_INVOCATIONS_COUNT
        case 0x002348U: // PS_INVOCATIONS_COUNT
        case Regs::kGen12GlobalMocs0:
        case Regs::kGen12GlobalMocs1:
        case Regs::kGen12GlobalMocs2:
        case Regs::kGen12GlobalMocs3:
        case Regs::kGen9LncfcMocs0:
        case Regs::kGen9LncfcMocs1:
        case Regs::kGen12L3Alloc:
        case Regs::kGen12FfMode2:
        case Regs::kGen12CsDebugMode2:
        case Regs::kGen6Gdrst:
        case Regs::kRcs0RingInstdone:
        case Regs::kRcs0RingResetCtl:
        case Regs::kBcs0RingResetCtl:
        case Regs::kGen11GfxMstrIrq:
        case Regs::kGen11GtIntrDw0:
        case Regs::kGen11RenderCopyIntrEn:
        case Regs::kGen11DisplayIntCtl:
        case Regs::kGen8DePipeIsrA:
        case Regs::kGen8DePipeImrA:
        case Regs::kGen8DePipeIirA:
        case Regs::kGen8DePipeIerA:
        case Regs::kCurCtlA:
        case Regs::kCurBaseA:
        case Regs::kCurPosA:
        case Regs::kBxtBlcPwmCtl1:
        case Regs::kBxtBlcPwmFreq1:
        case Regs::kBxtBlcPwmDuty1:
        // Stage G: GT Forcewake & Engine Discovery (RCS0 / BCS0)
        case Regs::kForcewakeAckRenderGen9:
        case Regs::kForcewakeAckGtGen9:
        case Regs::kGen12MirrorFuse3:
        case Regs::kGen6GtCoreStatus:
        case Regs::kRcs0RingTail:
        case Regs::kRcs0RingHead:
        case Regs::kRcs0RingStart:
        case Regs::kRcs0RingCtl:
        case Regs::kRcs0RingActhd:
        case Regs::kRcs0RingHwsPga:
        case Regs::kRcs0RingMiMode:
        case Regs::kRcs0ExeclistStatusLo:
        case Regs::kRcs0ExeclistStatusHi:
        case Regs::kRcs0RingModeGen7:
        case Regs::kRcs0RingTimestamp:
        case Regs::kBcs0RingTail:
        case Regs::kBcs0RingHead:
        case Regs::kBcs0RingStart:
        case Regs::kBcs0RingCtl:
        case Regs::kBcs0RingActhd:
        case Regs::kBcs0RingHwsPga:
        case Regs::kBcs0RingMiMode:
        case Regs::kBcs0RingModeGen7:
        case Regs::kBcs0RingTimestamp:
        case Regs::kBcs0ExeclistStatusLo:
        case Regs::kBcs0ExeclistStatusHi:
            return true;
        default:
            return false;
    }
}

bool IntelXeMMIO::isAllowedHardwareWriteReg(uint32_t offset) {
    switch (offset) {
        case Regs::kGen12GlobalMocs0:
        case Regs::kGen12GlobalMocs1:
        case Regs::kGen12GlobalMocs2:
        case Regs::kGen12GlobalMocs3:
        case Regs::kGen9LncfcMocs0:
        case Regs::kGen9LncfcMocs1:
        case Regs::kGen12L3Alloc:
        case Regs::kGen12FfMode2:
        case Regs::kGen12CsDebugMode2:
        case Regs::kGen6Gdrst:
        case Regs::kRcs0RingResetCtl:
        case Regs::kBcs0RingResetCtl:
        case Regs::kPwrWellCtlDriver:
        case Regs::kIclPwrWellCtlAux2:
        case Regs::kIclPwrWellCtlDdi2:
        case Regs::kPchPpControl:
        case Regs::kPsCtl1A:
        case Regs::kPsWinPos1A:
        case Regs::kPsWinSz1A:
        case Regs::kGen11GfxMstrIrq:
        case Regs::kGen11RenderCopyIntrEn:
        case Regs::kGen11DisplayIntCtl:
        case Regs::kGen8DePipeImrA:
        case Regs::kGen8DePipeIerA:
        case Regs::kDdiAuxCtlA:
        case Regs::kDdiAuxDataA0:
        case 0x64018U:
        case 0x6401CU:
        case 0x64020U:
        case Regs::kDdiAuxDataA4:
        case Regs::kTransHTotalA:
        case Regs::kTransHBlankA:
        case Regs::kTransHSyncA:
        case Regs::kTransVTotalA:
        case Regs::kTransVBlankA:
        case Regs::kTransVSyncA:
        case Regs::kPipeSrcSzA:
        case Regs::kTransDdiFuncCtlA:
        case Regs::kTransConfA:
        case Regs::kPlaneStrideA:
        case Regs::kPlaneSizeA:
        case Regs::kPlaneCtlA:
        case Regs::kPlaneSurfA:
        case Regs::kPlaneSurfLiveA:
        case Regs::kDdiBufCtlA:
        case Regs::kGfxFlshCntlGen6:
        case Regs::kGen12GfxTlbInvCr:
        case Regs::kGen12BltTlbInvCr:
        case Regs::kGen8DePipeIirA:
        case Regs::kCurCtlA:
        case Regs::kCurBaseA:
        case Regs::kCurPosA:
        case Regs::kBxtBlcPwmDuty1:
        // Stage G: GT Forcewake
        case Regs::kForcewakeRenderGen9:
        case Regs::kForcewakeGtGen9:
        // Stage H: BCS0 Ring & Gen12 Execlists Submission
        case Regs::kBcs0RingTail:
        case Regs::kBcs0RingHead:
        case Regs::kBcs0RingStart:
        case Regs::kBcs0RingCtl:
        case Regs::kBcs0RingHwsPga:
        case Regs::kBcs0RingModeGen7:
        case Regs::kBcs0ExeclistSq0Lo:
        case Regs::kBcs0ExeclistSq0Hi:
        case Regs::kBcs0ExeclistCtrl:
        // Stage H.5: RCS0 3D Engine Execlists Submission
        case Regs::kRcs0RingHwsPga:
        case Regs::kRcs0RingModeGen7:
        case Regs::kRcs0ExeclistSq0Lo:
        case Regs::kRcs0ExeclistSq0Hi:
        case Regs::kRcs0ExeclistCtrl:
            return true;
        default:
            return false;
    }
}

bool IntelXeMMIO::read32(uint32_t offset, uint32_t &outValue) const {
    if (!isMapped()) {
        XE_MMIO_LOG("read32(0x%06x) rejected: BAR0 not mapped", offset);
        return false;
    }

    if ((offset & 0x3U) != 0) {
        XE_MMIO_LOG("read32(0x%06x) rejected: unaligned offset", offset);
        return false;
    }

    if (static_cast<uint64_t>(offset) + sizeof(uint32_t) > fMmioLimit) {
        XE_MMIO_LOG("read32(0x%06x) rejected: outside 2 MB MMIO region (limit=0x%llx)",
                    offset, static_cast<unsigned long long>(fMmioLimit));
        return false;
    }

    if (!isAllowedReadOnlyDisplayReg(offset)) {
        XE_MMIO_LOG("read32(0x%06x) rejected: register not in Stage 2.3 allowlist", offset);
        return false;
    }

    const volatile uint32_t *reg =
        reinterpret_cast<const volatile uint32_t *>(fMmioBase + offset);
    const uint32_t val = *reg;
    __asm__ volatile("" ::: "memory");

    // 0xFFFFFFFF may indicate an unpowered domain, unclaimed register, or bus abort.
    if (val == 0xFFFFFFFFU) {
        XE_MMIO_LOG("WARNING: reg 0x%06x returned 0xFFFFFFFF (unpowered/unclaimed/abort)", offset);
        outValue = val;
        return false;
    }

    outValue = val;
    return true;
}

bool IntelXeMMIO::write32(uint32_t offset, uint32_t value) {
    if (!fWritesEnabled || !isMappedWritable()) {
        XE_MMIO_LOG("write32(0x%06x) blocked: read-only policy or no RW mapping", offset);
        return false;
    }
    if ((offset & 0x3U) != 0) {
        return false;
    }
    if (static_cast<uint64_t>(offset) + sizeof(uint32_t) > fMmioLimit) {
        return false;
    }
    if (!isAllowedHardwareWriteReg(offset)) {
        XE_MMIO_LOG("write32(0x%06x) rejected: outside hardware write allowlist", offset);
        return false;
    }

    volatile uint32_t *reg =
        reinterpret_cast<volatile uint32_t *>(fMmioRwBase + offset);
    *reg = value;
    __asm__ volatile("" ::: "memory");
    return true;
}

bool IntelXeMMIO::writeGgttPte64(uint32_t entryIndex, uint64_t pteValue) {
    if (!fWritesEnabled || !isMappedWritable()) {
        return false;
    }
    const uint64_t ggttByteOffset = IntelXe::kGgttOffset + static_cast<uint64_t>(entryIndex) * 8ULL;
    if (ggttByteOffset + sizeof(uint64_t) > fRwMappedLength ||
        ggttByteOffset + sizeof(uint64_t) > (IntelXe::kGgttOffset + IntelXe::kGgttSize)) {
        return false;
    }
    volatile uint64_t *pte =
        reinterpret_cast<volatile uint64_t *>(fMmioRwBase + ggttByteOffset);
    *pte = pteValue;
    __asm__ volatile("" ::: "memory");
    return true;
}

bool IntelXeMMIO::readGgttPte64(uint32_t entryIndex, uint64_t &outPte) const {
    outPte = 0;
    if (!isMapped()) {
        return false;
    }
    const uint64_t ggttByteOffset = IntelXe::kGgttOffset + static_cast<uint64_t>(entryIndex) * 8ULL;
    if (ggttByteOffset + sizeof(uint64_t) > fMappedLength ||
        ggttByteOffset + sizeof(uint64_t) > (IntelXe::kGgttOffset + IntelXe::kGgttSize)) {
        return false;
    }
    const volatile uint64_t *pte =
        reinterpret_cast<const volatile uint64_t *>(fMmioBase + ggttByteOffset);
    outPte = *pte;
    __asm__ volatile("" ::: "memory");
    return true;
}

bool IntelXeMMIO::captureDisplaySnapshot(DisplayEngineSnapshot &outSnapshot) const {
    outSnapshot = {};

    // Read-before / read-after bracketing to detect concurrent changes without writing GPU.
    uint32_t preTransConf = 0;
    uint32_t prePlaneCtl  = 0;
    uint32_t prePlaneSurf = 0;
    const bool preOk =
        read32(Regs::kTransConfA, preTransConf) &&
        read32(Regs::kPlaneCtlA, prePlaneCtl) &&
        read32(Regs::kPlaneSurfA, prePlaneSurf);

    const bool transOk      = read32(Regs::kTransConfA, outSnapshot.rawTransConfA);
    const bool transDdiOk   = read32(Regs::kTransDdiFuncCtlA, outSnapshot.rawTransDdiFuncCtlA);
    const bool planeCtlOk   = read32(Regs::kPlaneCtlA, outSnapshot.rawPlaneCtlA);
    const bool planeStrOk   = read32(Regs::kPlaneStrideA, outSnapshot.rawPlaneStrideA);
    const bool planeSizeOk  = read32(Regs::kPlaneSizeA, outSnapshot.rawPlaneSizeA);
    const bool planeSurfOk  = read32(Regs::kPlaneSurfA, outSnapshot.rawPlaneSurfA);
    const bool ddiBufOk     = read32(Regs::kDdiBufCtlA, outSnapshot.rawDdiBufCtlA);

    uint32_t postTransConf = 0;
    uint32_t postPlaneCtl  = 0;
    uint32_t postPlaneSurf = 0;
    const bool postOk =
        read32(Regs::kTransConfA, postTransConf) &&
        read32(Regs::kPlaneCtlA, postPlaneCtl) &&
        read32(Regs::kPlaneSurfA, postPlaneSurf);

    if (preOk && postOk) {
        if (preTransConf != postTransConf ||
            prePlaneCtl  != postPlaneCtl  ||
            prePlaneSurf != postPlaneSurf ||
            outSnapshot.rawTransConfA != preTransConf ||
            outSnapshot.rawPlaneCtlA  != prePlaneCtl  ||
            outSnapshot.rawPlaneSurfA != prePlaneSurf) {
            outSnapshot.changedDuringCapture = true;
        }
    }

    if (!transOk && !transDdiOk && !planeCtlOk && !planeStrOk &&
        !planeSizeOk && !planeSurfOk && !ddiBufOk) {
        outSnapshot.integrity = SnapshotIntegrity::Unavailable;
        return false;
    }

    // Track per-register availability before semantic decoding
    if (transOk) {
        outSnapshot.transcoderEnabled.value =
            (outSnapshot.rawTransConfA & Regs::kTransConfEnable) != 0;
        outSnapshot.transcoderEnabled.status = ParamStatus::Ok;
    }
    if (ddiBufOk) {
        outSnapshot.ddiEnabled.value =
            (outSnapshot.rawDdiBufCtlA & Regs::kDdiBufCtlEnable) != 0;
        outSnapshot.ddiEnabled.status = ParamStatus::Ok;
    }
    if (planeCtlOk) {
        outSnapshot.planeEnabled.value =
            (outSnapshot.rawPlaneCtlA & Regs::kPlaneCtlEnable) != 0;
        outSnapshot.planeEnabled.status = ParamStatus::Ok;
    }
    if (planeSizeOk) {
        outSnapshot.planeWidth.value  = (outSnapshot.rawPlaneSizeA & 0x1FFFU) + 1U;
        outSnapshot.planeHeight.value = ((outSnapshot.rawPlaneSizeA >> 16) & 0x1FFFU) + 1U;
        outSnapshot.planeWidth.status  = ParamStatus::Ok;
        outSnapshot.planeHeight.status = ParamStatus::Ok;
    }
    if (planeStrOk) {
        outSnapshot.planeStride.value  = outSnapshot.rawPlaneStrideA & Regs::kPlaneStrideMask;
        outSnapshot.planeStride.status = ParamStatus::Ok;
    }
    if (planeSurfOk) {
        outSnapshot.surfaceAddress.value  = outSnapshot.rawPlaneSurfA & Regs::kPlaneSurfAddrMask;
        outSnapshot.surfaceAddress.status = ParamStatus::Ok;
    }
    if (transDdiOk) {
        const uint32_t mode = (outSnapshot.rawTransDdiFuncCtlA & Regs::kTransDdiModeMask)
                              >> Regs::kTransDdiModeShift;
        switch (mode) {
            case 0: outSnapshot.displayMode = { DisplayModeKind::Hdmi,  ParamStatus::Ok }; break;
            case 1: outSnapshot.displayMode = { DisplayModeKind::Dvi,   ParamStatus::Ok }; break;
            case 2: outSnapshot.displayMode = { DisplayModeKind::DpSst, ParamStatus::Ok }; break;
            case 3: outSnapshot.displayMode = { DisplayModeKind::DpMst, ParamStatus::Ok }; break;
            default: outSnapshot.displayMode = { DisplayModeKind::Other, ParamStatus::Unconfirmed }; break;
        }
    }

    decodeAndValidate(outSnapshot);
    return true;
}

void IntelXeMMIO::decodeAndValidate(DisplayEngineSnapshot &snap) {
    // Decode Pixel Format & Tiling from PLANE_CTL_A
    if (snap.planeEnabled.status == ParamStatus::Ok) {
        const uint32_t fmt = (snap.rawPlaneCtlA & Regs::kPlaneCtlFormatMask)
                             >> Regs::kPlaneCtlFormatShift;
        switch (fmt) {
            case 0x0: snap.pixelFormat = { PixelFormatKind::YUV422,      ParamStatus::Ok }; break;
            case 0x1: snap.pixelFormat = { PixelFormatKind::NV12,        ParamStatus::Ok }; break;
            case 0x2: snap.pixelFormat = { PixelFormatKind::XRGB2101010, ParamStatus::Ok }; break;
            case 0x4: snap.pixelFormat = { PixelFormatKind::XRGB8888,    ParamStatus::Ok }; break;
            default:  snap.pixelFormat = { PixelFormatKind::Other,       ParamStatus::Unconfirmed }; break;
        }

        const uint32_t tile = (snap.rawPlaneCtlA & Regs::kPlaneCtlTiledMask)
                              >> Regs::kPlaneCtlTiledShift;
        switch (tile) {
            case 0x0: snap.tilingMode = { TilingMode::Linear, ParamStatus::Ok }; break;
            case 0x1: snap.tilingMode = { TilingMode::XTiled, ParamStatus::Ok }; break;
            case 0x4: snap.tilingMode = { TilingMode::YTiled, ParamStatus::Ok }; break;
            default:  snap.tilingMode = { TilingMode::Other,  ParamStatus::Unconfirmed }; break;
        }
    }

    // Compute bytesPerRow only when stride, tiling, and format are known & consistent.
    if (snap.planeStride.status == ParamStatus::Ok &&
        snap.tilingMode.status  == ParamStatus::Ok) {
        uint32_t unitBytes = 0;
        switch (snap.tilingMode.value) {
            case TilingMode::Linear: unitBytes = 64U;  break; // 64-byte chunks
            case TilingMode::XTiled: unitBytes = 512U; break; // 512-byte X-tile width
            case TilingMode::YTiled: unitBytes = 128U; break; // 128-byte Y-tile width
            default:                 unitBytes = 0U;   break;
        }

        if (unitBytes > 0 && snap.planeStride.value > 0) {
            const uint32_t bpr = snap.planeStride.value * unitBytes;
            snap.bytesPerRow = { bpr, ParamStatus::Ok };

            // Cross-check bytesPerRow >= planeWidth * 4 for 32-bpp RGB formats
            if (snap.planeWidth.status == ParamStatus::Ok &&
                (snap.pixelFormat.value == PixelFormatKind::XRGB8888 ||
                 snap.pixelFormat.value == PixelFormatKind::XRGB2101010)) {
                if (bpr < snap.planeWidth.value * 4U) {
                    snap.bytesPerRow.status = ParamStatus::Inconsistent;
                }
            }
        } else {
            snap.bytesPerRow.status = ParamStatus::Unconfirmed;
        }
    }

    // Cross-register consistency check
    bool anyUnavailable =
        (snap.transcoderEnabled.status == ParamStatus::Unavailable) ||
        (snap.ddiEnabled.status        == ParamStatus::Unavailable) ||
        (snap.planeEnabled.status      == ParamStatus::Unavailable) ||
        (snap.planeWidth.status        == ParamStatus::Unavailable) ||
        (snap.planeStride.status       == ParamStatus::Unavailable) ||
        (snap.surfaceAddress.status    == ParamStatus::Unavailable) ||
        (snap.displayMode.status       == ParamStatus::Unavailable);

    bool contradiction = snap.changedDuringCapture ||
                         (snap.bytesPerRow.status == ParamStatus::Inconsistent);

    if (!anyUnavailable) {
        // Active plane with disabled transcoder or disabled DDI is contradictory
        if (snap.planeEnabled.value &&
            (!snap.transcoderEnabled.value || !snap.ddiEnabled.value)) {
            contradiction = true;
            snap.planeEnabled.status      = ParamStatus::Inconsistent;
            snap.transcoderEnabled.status = ParamStatus::Inconsistent;
        }
        // GGTT offset 0 is valid (commonly used by UEFI GOP at BDSM + 0),
        // but mark as Suspicious until GGTT PTE resolution confirms backing memory.
        if (snap.planeEnabled.value && snap.surfaceAddress.value == 0) {
            snap.surfaceAddress.status = ParamStatus::Suspicious;
        }
    }

    if (contradiction) {
        snap.integrity = SnapshotIntegrity::Inconsistent;
    } else if (anyUnavailable) {
        snap.integrity = SnapshotIntegrity::Partial;
    } else {
        snap.integrity = SnapshotIntegrity::Valid;
    }
}

void IntelXeMMIO::logDisplaySnapshot(const DisplayEngineSnapshot &snap) {
    XE_MMIO_LOG("=== Gen12 Display Engine Snapshot (Integrity=%s, Torn=%d) ===",
                integrityStr(snap.integrity), snap.changedDuringCapture ? 1 : 0);
    XE_MMIO_LOG("  TRANS_CONF_A         (0x70008) = 0x%08x [enabled=%d, %s]",
                snap.rawTransConfA, snap.transcoderEnabled.value ? 1 : 0,
                statusStr(snap.transcoderEnabled.status));
    XE_MMIO_LOG("  TRANS_DDI_FUNC_CTL_A (0x60400) = 0x%08x [mode=%u, %s]",
                snap.rawTransDdiFuncCtlA,
                static_cast<unsigned>(snap.displayMode.value),
                statusStr(snap.displayMode.status));
    XE_MMIO_LOG("  PLANE_CTL_A          (0x70180) = 0x%08x [enabled=%d, fmt=%u, tile=%u]",
                snap.rawPlaneCtlA, snap.planeEnabled.value ? 1 : 0,
                static_cast<unsigned>(snap.pixelFormat.value),
                static_cast<unsigned>(snap.tilingMode.value));
    XE_MMIO_LOG("  PLANE_STRIDE_A       (0x70188) = 0x%08x [units=%u (%s), bpr=%u (%s)]",
                snap.rawPlaneStrideA,
                snap.planeStride.value, statusStr(snap.planeStride.status),
                snap.bytesPerRow.value, statusStr(snap.bytesPerRow.status));
    XE_MMIO_LOG("  PLANE_SIZE_A         (0x70190) = 0x%08x [%ux%u (%s)]",
                snap.rawPlaneSizeA,
                snap.planeWidth.value, snap.planeHeight.value,
                statusStr(snap.planeWidth.status));
    XE_MMIO_LOG("  PLANE_SURF_A         (0x7019C) = 0x%08x [ggtt=0x%08x (%s)]",
                snap.rawPlaneSurfA,
                snap.surfaceAddress.value, statusStr(snap.surfaceAddress.status));
    XE_MMIO_LOG("  DDI_BUF_CTL_A        (0x64000) = 0x%08x [enabled=%d, %s]",
                snap.rawDdiBufCtlA, snap.ddiEnabled.value ? 1 : 0,
                statusStr(snap.ddiEnabled.status));
}

} // namespace IntelXe
