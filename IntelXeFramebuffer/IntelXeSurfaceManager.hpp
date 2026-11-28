#pragma once

#include <stdint.h>
#include <stddef.h>
#include "Shared/IntelXeTypes.hpp"
#include "IntelXeMemoryManager.hpp"
#include "IntelXeRegisters.hpp"

namespace IntelXe {

constexpr size_t   kMaxSurfaces             = 64;
constexpr uint32_t kMaxSurfaceDimension     = 16384U;
constexpr uint32_t kGen12LinearStrideAlign  = 64U;   // 64-byte chunks for PLANE_STRIDE_A
constexpr uint32_t kGen12XTiledWidthAlign   = 512U;  // Tile-X width in bytes
constexpr uint32_t kGen12XTiledHeightAlign  = 8U;    // Tile-X height in rows
constexpr uint32_t kGen12YTiledWidthAlign   = 128U;  // Tile-Y width in bytes
constexpr uint32_t kGen12YTiledHeightAlign  = 32U;   // Tile-Y height in rows
constexpr uint32_t kGen12MaxPlaneStride64B  = Regs::kPlaneStrideMask; // 0x7FF = 2047 chunks

struct SurfaceCreateParams {
    uint32_t        width       = 0;
    uint32_t        height      = 0;
    PixelFormatKind format      = PixelFormatKind::XRGB8888;
    TilingMode      tiling      = TilingMode::Linear;
    bool            cpuVisible  = true;
    bool            scanoutGoal = true;
};

struct SurfaceLayout {
    uint32_t        width            = 0;
    uint32_t        height           = 0;
    PixelFormatKind format           = PixelFormatKind::Unknown;
    TilingMode      tiling           = TilingMode::Unknown;
    uint32_t        bytesPerPixel    = 0;
    uint32_t        strideBytes      = 0;
    uint32_t        strideUnits64B   = 0;
    uint32_t        alignedHeight    = 0;
    uint64_t        surfaceSizeBytes = 0;
    uint64_t        surfaceAlign     = kGgttPageSize;
    bool            valid            = false;
};

struct SurfaceDesc {
    uint32_t        surfaceId       = 0;
    SurfaceLayout   layout {};
    uint32_t        memoryObjectId  = 0;
    uint64_t        cpuPhysAddr     = 0;
    void           *cpuVirtAddr     = nullptr;
    uint64_t        ggttOffset      = kInvalidGgttOffset;
    bool            ggttMapped      = false;
    bool            scanoutEligible = false; // Requires valid GGTT mapping + Gen12 plane constraints
    bool            active          = false;
};

struct ScanoutValidationResult {
    bool     eligible      = false;
    uint32_t planeSurfReg  = 0; // Prepared PLANE_SURF_A value (NOT written to hardware)
    uint32_t planeStrideReg = 0; // Prepared PLANE_STRIDE_A value (NOT written to hardware)
    const char *reason     = "uninitialized";
};

class IntelXeSurfaceManager {
public:
    IntelXeSurfaceManager() = default;
    ~IntelXeSurfaceManager();

    IntelXeSurfaceManager(const IntelXeSurfaceManager &) = delete;
    IntelXeSurfaceManager &operator=(const IntelXeSurfaceManager &) = delete;

    static bool bytesPerPixelForFormat(PixelFormatKind fmt, uint32_t &outBpp);
    static bool isFormatSupportedForScanout(PixelFormatKind fmt);
    static bool computeSurfaceLayout(const SurfaceCreateParams &params, SurfaceLayout &outLayout);
    static bool fillDiagnosticBuffer(uint8_t *buffer, uint32_t width, uint32_t height,
                                     uint32_t strideBytes, PixelFormatKind format);

    bool initialize(IntelXeMemoryManager *memMgr);
    void shutdown();

    bool isInitialized() const { return fInitialized; }
    size_t activeSurfaceCount() const { return fActiveCount; }

    bool createSurface(const SurfaceCreateParams &params, uint32_t &outSurfaceId);
    bool destroySurface(uint32_t surfaceId);
    bool fillDiagnosticPattern(uint32_t surfaceId);

    bool bindToGgtt(uint32_t surfaceId, GgttCachePolicy cache = GgttCachePolicy::Uncached);
    bool unbindFromGgtt(uint32_t surfaceId);

    ScanoutValidationResult validateForScanout(uint32_t surfaceId) const;
    const SurfaceDesc *getSurface(uint32_t surfaceId) const;

private:
    SurfaceDesc *findSurface(uint32_t surfaceId);
    const SurfaceDesc *findSurfaceConst(uint32_t surfaceId) const;
    void refreshScanoutEligibility(SurfaceDesc &surf) const;

    SurfaceDesc           fSurfaces[kMaxSurfaces] {};
    IntelXeMemoryManager *fMemMgr      = nullptr;
    size_t                fActiveCount = 0;
    uint32_t              fNextId      = 1;
    bool                  fInitialized = false;
};

} // namespace IntelXe
