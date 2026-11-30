#include "IntelXeSurfaceManager.hpp"

namespace IntelXe {

namespace {

bool alignUpU32(uint32_t value, uint32_t align, uint32_t &outAligned) {
    outAligned = 0;
    if (align == 0 || value == 0) {
        return false;
    }
    const uint64_t rem = static_cast<uint64_t>(value) % align;
    const uint64_t res = (rem == 0) ? value : (static_cast<uint64_t>(value) + (align - rem));
    if (res > UINT32_MAX) {
        return false;
    }
    outAligned = static_cast<uint32_t>(res);
    return true;
}

} // namespace

IntelXeSurfaceManager::~IntelXeSurfaceManager() {
    shutdown();
}

bool IntelXeSurfaceManager::bytesPerPixelForFormat(PixelFormatKind fmt, uint32_t &outBpp) {
    switch (fmt) {
        case PixelFormatKind::XRGB8888:
        case PixelFormatKind::XRGB2101010:
            outBpp = 4U;
            return true;
        case PixelFormatKind::YUV422:
            outBpp = 2U;
            return true;
        default:
            outBpp = 0U;
            return false;
    }
}

bool IntelXeSurfaceManager::isFormatSupportedForScanout(PixelFormatKind fmt) {
    return (fmt == PixelFormatKind::XRGB8888 || fmt == PixelFormatKind::XRGB2101010);
}

bool IntelXeSurfaceManager::fillDiagnosticBuffer(uint8_t *buffer, uint32_t width, uint32_t height,
                                                 uint32_t strideBytes, PixelFormatKind format) {
    if (!buffer || width == 0 || height == 0 || !isFormatSupportedForScanout(format)) {
        return false;
    }
    const uint64_t minRowBytes = static_cast<uint64_t>(width) * 4ULL;
    if (strideBytes < minRowBytes || (strideBytes & 0x3U) != 0) {
        return false;
    }

    // Diagnostic RGB color bars use an 8-bit source palette, packed below for the target format.
    static constexpr uint32_t kBars[8] = {
        0x00FFFFFFU, // White
        0x00FFFF00U, // Yellow
        0x0000FFFFU, // Cyan
        0x0000FF00U, // Green
        0x00FF00FFU, // Magenta
        0x00FF0000U, // Red
        0x000000FFU, // Blue
        0x00181820U  // Dark Slate
    };

    for (uint32_t y = 0; y < height; ++y) {
        uint32_t *row = reinterpret_cast<uint32_t *>(
            buffer + static_cast<uint64_t>(y) * static_cast<uint64_t>(strideBytes));

        const bool isBorderY = (y < 4U) || (y >= height - 4U);
        const bool isCenterY = (y >= (height / 2U - 1U)) && (y <= (height / 2U + 1U));

        for (uint32_t x = 0; x < width; ++x) {
            const bool isBorderX = (x < 4U) || (x >= width - 4U);
            const bool isCenterX = (x >= (width / 2U - 1U)) && (x <= (width / 2U + 1U));

            uint32_t pixel = 0x00101824U; // Deep background
            if (isBorderY || isBorderX) {
                pixel = 0x00FFFFFFU; // High-contrast 4px frame border
            } else if ((x < 64U && y < 64U) || (x >= width - 64U && y >= height - 64U)) {
                pixel = 0x0000FF00U; // Top-left & bottom-right 64x64 alignment squares
            } else if ((x >= width - 64U && y < 64U) || (x < 64U && y >= height - 64U)) {
                pixel = 0x00FF0000U; // Opposite corner 64x64 calibration squares
            } else if (isCenterY || isCenterX) {
                pixel = 0x00FFFF00U; // Center crosshair
            } else if (y < height / 3U) {
                const uint32_t barIdx = (x * 8U) / width;
                pixel = kBars[barIdx & 7U];
            } else if (y >= (height * 2U) / 3U) {
                // Stride & addressing checkerboard (32x32 tiles)
                const bool chk = (((x >> 5) ^ (y >> 5)) & 1U) != 0;
                pixel = chk ? 0x003060C0U : 0x00142030U;
            }
            if (format == PixelFormatKind::XRGB2101010) {
                const uint32_t red   = (pixel >> 16) & 0xFFU;
                const uint32_t green = (pixel >> 8) & 0xFFU;
                const uint32_t blue  = pixel & 0xFFU;
                const uint32_t r10 = (red * 1023U + 127U) / 255U;
                const uint32_t g10 = (green * 1023U + 127U) / 255U;
                const uint32_t b10 = (blue * 1023U + 127U) / 255U;
                pixel = (r10 << 20) | (g10 << 10) | b10;
            }
            row[x] = pixel;
        }
    }
    return true;
}

bool IntelXeSurfaceManager::fillDiagnosticPattern(uint32_t surfaceId) {
    if (!fInitialized) {
        return false;
    }
    SurfaceDesc *surf = findSurface(surfaceId);
    if (!surf || !surf->cpuVirtAddr || !surf->layout.valid) {
        return false;
    }
    return fillDiagnosticBuffer(static_cast<uint8_t *>(surf->cpuVirtAddr),
                                surf->layout.width,
                                surf->layout.height,
                                surf->layout.strideBytes,
                                surf->layout.format);
}

bool IntelXeSurfaceManager::computeSurfaceLayout(const SurfaceCreateParams &params,
                                                 SurfaceLayout &outLayout) {
    outLayout = {};
    if (params.width == 0 || params.height == 0 ||
        params.width > kMaxSurfaceDimension || params.height > kMaxSurfaceDimension) {
        return false;
    }

    uint32_t bpp = 0;
    if (!bytesPerPixelForFormat(params.format, bpp)) {
        return false;
    }

    uint32_t strideAlign = 0;
    uint32_t heightAlign = 1U;
    switch (params.tiling) {
        case TilingMode::Linear:
            strideAlign = kGen12LinearStrideAlign;
            heightAlign = 1U;
            break;
        case TilingMode::XTiled:
            strideAlign = kGen12XTiledWidthAlign;
            heightAlign = kGen12XTiledHeightAlign;
            break;
        case TilingMode::YTiled:
            strideAlign = kGen12YTiledWidthAlign;
            heightAlign = kGen12YTiledHeightAlign;
            break;
        default:
            return false;
    }

    const uint64_t rawRowBytes = static_cast<uint64_t>(params.width) * static_cast<uint64_t>(bpp);
    if (rawRowBytes == 0 || rawRowBytes > UINT32_MAX) {
        return false;
    }

    uint32_t strideBytes = 0;
    if (!alignUpU32(static_cast<uint32_t>(rawRowBytes), strideAlign, strideBytes)) {
        return false;
    }

    const uint32_t strideUnits64B = strideBytes / kGen12LinearStrideAlign;
    if (strideUnits64B == 0 || strideUnits64B > kGen12MaxPlaneStride64B) {
        return false;
    }

    uint32_t alignedHeight = 0;
    if (!alignUpU32(params.height, heightAlign, alignedHeight)) {
        return false;
    }

    const uint64_t rawSize = static_cast<uint64_t>(strideBytes) * static_cast<uint64_t>(alignedHeight);
    const uint64_t pageMask = kGgttPageSize - 1ULL;
    if (rawSize == 0 || rawSize > (UINT64_MAX - pageMask)) {
        return false;
    }
    const uint64_t alignedSize = (rawSize + pageMask) & ~pageMask;
    if (alignedSize == 0 || alignedSize > kMaxSingleAllocBytes) {
        return false;
    }

    outLayout.width            = params.width;
    outLayout.height           = params.height;
    outLayout.format           = params.format;
    outLayout.tiling           = params.tiling;
    outLayout.bytesPerPixel    = bpp;
    outLayout.strideBytes      = strideBytes;
    outLayout.strideUnits64B   = strideUnits64B;
    outLayout.alignedHeight    = alignedHeight;
    outLayout.surfaceSizeBytes = alignedSize;
    outLayout.surfaceAlign     = kGgttPageSize;
    outLayout.valid            = true;
    return true;
}

bool IntelXeSurfaceManager::initialize(IntelXeMemoryManager *memMgr) {
    shutdown();
    if (!memMgr || !memMgr->isInitialized()) {
        return false;
    }
    fMemMgr      = memMgr;
    fInitialized = true;
    return true;
}

void IntelXeSurfaceManager::shutdown() {
    for (size_t i = 0; i < kMaxSurfaces; ++i) {
        if (fSurfaces[i].active) {
            if (fMemMgr && fMemMgr->isInitialized() && fSurfaces[i].memoryObjectId != 0) {
                fMemMgr->release(fSurfaces[i].memoryObjectId);
            }
            fSurfaces[i] = {};
        }
    }
    fMemMgr      = nullptr;
    fActiveCount = 0;
    fNextId      = 1;
    fInitialized = false;
}

bool IntelXeSurfaceManager::createSurface(const SurfaceCreateParams &params, uint32_t &outSurfaceId) {
    outSurfaceId = 0;
    if (!fInitialized || !fMemMgr || !fMemMgr->isInitialized() || fActiveCount >= kMaxSurfaces) {
        return false;
    }

    SurfaceLayout layout {};
    if (!computeSurfaceLayout(params, layout)) {
        return false;
    }

    size_t freeIdx = kMaxSurfaces;
    for (size_t i = 0; i < kMaxSurfaces; ++i) {
        if (!fSurfaces[i].active) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx >= kMaxSurfaces) {
        return false;
    }

    uint32_t memFlags = MemFlags::GpuVisible | MemFlags::Contiguous | MemFlags::WriteCombine;
    if (params.cpuVisible) {
        memFlags |= MemFlags::CpuVisible;
    }
    if (params.scanoutGoal && isFormatSupportedForScanout(params.format)) {
        memFlags |= MemFlags::ScanoutEligible;
    }

    uint32_t memId = 0;
    if (!fMemMgr->allocate(layout.surfaceSizeBytes, layout.surfaceAlign,
                           MemoryUsage::Framebuffer, memFlags, memId)) {
        // Large 1080p/4K surfaces (~8MB+) cannot always be satisfied from a single
        // contiguous physical run on live macOS; IntelXeGopScanout maps individual
        // 4KB pages via getPagePhysAddr(), so scatter-gather fallback is safe here.
        if (!fMemMgr->allocate(layout.surfaceSizeBytes, layout.surfaceAlign,
                               MemoryUsage::Framebuffer,
                               memFlags & ~static_cast<uint32_t>(MemFlags::Contiguous),
                               memId)) {
            return false;
        }
    }

    const GpuMemoryObject *memObj = fMemMgr->getObject(memId);
    if (!memObj) {
        fMemMgr->release(memId);
        return false;
    }

    SurfaceDesc &surf = fSurfaces[freeIdx];
    surf                 = {};
    surf.surfaceId       = fNextId++;
    surf.layout          = layout;
    surf.memoryObjectId  = memId;
    surf.cpuPhysAddr     = memObj->cpuPhysAddr;
    surf.cpuVirtAddr     = memObj->cpuVirtAddr;
    surf.ggttOffset      = memObj->ggttOffset;
    surf.ggttMapped      = memObj->ggttMapped;
    surf.scanoutEligible = false; // Explicitly NOT eligible until GGTT-mapped
    surf.active          = true;

    refreshScanoutEligibility(surf);
    ++fActiveCount;
    outSurfaceId = surf.surfaceId;
    return true;
}

bool IntelXeSurfaceManager::destroySurface(uint32_t surfaceId) {
    if (!fInitialized || surfaceId == 0) {
        return false;
    }
    SurfaceDesc *surf = findSurface(surfaceId);
    if (!surf) {
        return false;
    }

    if (fMemMgr && fMemMgr->isInitialized() && surf->memoryObjectId != 0) {
        fMemMgr->release(surf->memoryObjectId);
    }

    *surf = {};
    if (fActiveCount > 0) {
        --fActiveCount;
    }
    return true;
}

bool IntelXeSurfaceManager::bindToGgtt(uint32_t surfaceId, GgttCachePolicy cache) {
    if (!fInitialized || !fMemMgr || !fMemMgr->isInitialized()) {
        return false;
    }
    SurfaceDesc *surf = findSurface(surfaceId);
    if (!surf) {
        return false;
    }
    if (!fMemMgr->mapToGgtt(surf->memoryObjectId, cache, surf->layout.surfaceAlign)) {
        return false;
    }
    const GpuMemoryObject *memObj = fMemMgr->getObject(surf->memoryObjectId);
    if (!memObj) {
        return false;
    }
    surf->ggttOffset = memObj->ggttOffset;
    surf->ggttMapped = memObj->ggttMapped;
    refreshScanoutEligibility(*surf);
    return true;
}

bool IntelXeSurfaceManager::unbindFromGgtt(uint32_t surfaceId) {
    if (!fInitialized || !fMemMgr || !fMemMgr->isInitialized()) {
        return false;
    }
    SurfaceDesc *surf = findSurface(surfaceId);
    if (!surf) {
        return false;
    }
    const bool ok = fMemMgr->unmapFromGgtt(surf->memoryObjectId);
    surf->ggttOffset      = kInvalidGgttOffset;
    surf->ggttMapped      = false;
    surf->scanoutEligible = false;
    return ok;
}

void IntelXeSurfaceManager::refreshScanoutEligibility(SurfaceDesc &surf) const {
    surf.scanoutEligible = false;
    if (!surf.active || !surf.layout.valid) {
        return;
    }
    if (!isFormatSupportedForScanout(surf.layout.format)) {
        return;
    }
    if (!fMemMgr) {
        return;
    }
    const GpuMemoryObject *memObj = fMemMgr->getObject(surf.memoryObjectId);
    if (!memObj || !memObj->allocated || !(memObj->flags & MemFlags::ScanoutEligible)) {
        return;
    }
    if (!surf.ggttMapped || surf.ggttOffset == kInvalidGgttOffset) {
        return;
    }
    if ((surf.ggttOffset & (kGgttPageSize - 1ULL)) != 0) {
        return;
    }
    if (surf.ggttOffset > 0xFFFFFFFFULL ||
        surf.layout.surfaceSizeBytes > (0x100000000ULL - surf.ggttOffset)) {
        return;
    }
    surf.scanoutEligible = true;
}

ScanoutValidationResult IntelXeSurfaceManager::validateForScanout(uint32_t surfaceId) const {
    ScanoutValidationResult res {};
    if (!fInitialized) {
        res.reason = "surface_manager_uninitialized";
        return res;
    }
    const SurfaceDesc *surf = findSurfaceConst(surfaceId);
    if (!surf) {
        res.reason = "surface_not_found";
        return res;
    }
    if (!surf->layout.valid) {
        res.reason = "invalid_layout";
        return res;
    }
    if (!isFormatSupportedForScanout(surf->layout.format)) {
        res.reason = "unsupported_scanout_format";
        return res;
    }
    if (!surf->ggttMapped || surf->ggttOffset == kInvalidGgttOffset) {
        res.reason = "not_ggtt_mapped";
        return res;
    }
    if (!surf->scanoutEligible) {
        res.reason = "not_scanout_eligible";
        return res;
    }

    res.eligible       = true;
    res.planeSurfReg   = static_cast<uint32_t>(surf->ggttOffset) & Regs::kPlaneSurfAddrMask;
    res.planeStrideReg = surf->layout.strideUnits64B & Regs::kPlaneStrideMask;
    res.reason         = "ready_for_scanout";
    return res;
}

const SurfaceDesc *IntelXeSurfaceManager::getSurface(uint32_t surfaceId) const {
    return findSurfaceConst(surfaceId);
}

SurfaceDesc *IntelXeSurfaceManager::findSurface(uint32_t surfaceId) {
    if (surfaceId == 0) {
        return nullptr;
    }
    for (size_t i = 0; i < kMaxSurfaces; ++i) {
        if (fSurfaces[i].active && fSurfaces[i].surfaceId == surfaceId) {
            return &fSurfaces[i];
        }
    }
    return nullptr;
}

const SurfaceDesc *IntelXeSurfaceManager::findSurfaceConst(uint32_t surfaceId) const {
    if (surfaceId == 0) {
        return nullptr;
    }
    for (size_t i = 0; i < kMaxSurfaces; ++i) {
        if (fSurfaces[i].active && fSurfaces[i].surfaceId == surfaceId) {
            return &fSurfaces[i];
        }
    }
    return nullptr;
}

} // namespace IntelXe
