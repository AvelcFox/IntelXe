#pragma once

#include <stdint.h>
#include <stddef.h>
#include "IntelXeEDID.hpp"
#include "IntelXeMMIO.hpp"

namespace IntelXe {

constexpr size_t   kMaxDisplayModes     = 16;
constexpr uint32_t kGen12StrideAlign    = 64U;  // Linear plane stride alignment in bytes
constexpr uint32_t kDefaultRefresh16_16 = (60U << 16);

struct PixelFormatDesc {
    uint32_t bitsPerPixel     = 32;
    uint32_t bytesPerPixel    = 4;
    uint32_t componentCount   = 3;
    uint32_t bitsPerComponent = 8;
    uint32_t redMask          = 0x00FF0000U;
    uint32_t greenMask        = 0x0000FF00U;
    uint32_t blueMask         = 0x000000FFU;
};

struct DisplayModeDesc {
    uint32_t           modeId         = 0;
    uint32_t           width          = 0;
    uint32_t           height         = 0;
    uint32_t           refresh16_16   = 0;
    uint32_t           bytesPerRow    = 0;
    bool               isNative       = false;
    bool               isDefault      = false;
    bool               isSafe         = true;
    EdidDetailedTiming detailedTiming {};
};

class DisplayModeTable {
public:
    DisplayModeTable() = default;

    void clear();
    bool buildFromEdid(const EdidInfo &edid);
    bool buildFromHardwareSnapshot(const DisplayEngineSnapshot &snap);
    bool addMode(uint32_t width, uint32_t height, uint32_t refresh16_16,
                 bool isNative, bool isDefault, const EdidDetailedTiming *timing = nullptr);
    void addScaledLaptopModes(uint32_t nativeWidth, uint32_t nativeHeight, uint32_t refresh16_16);

    size_t count() const { return fCount; }
    const DisplayModeDesc *at(size_t idx) const;
    const DisplayModeDesc *findById(uint32_t modeId) const;
    const DisplayModeDesc *defaultMode() const;

    static PixelFormatDesc defaultPixelFormat();
    static bool computeAlignedStride(uint32_t width, uint32_t bytesPerPixel,
                                     uint32_t alignBytes, uint32_t &outStride);

private:
    DisplayModeDesc fModes[kMaxDisplayModes] {};
    size_t          fCount = 0;
};

} // namespace IntelXe
