#include "IntelXeDisplayMode.hpp"

namespace IntelXe {

void DisplayModeTable::clear() {
    fCount = 0;
}

PixelFormatDesc DisplayModeTable::defaultPixelFormat() {
    return PixelFormatDesc {};
}

bool DisplayModeTable::computeAlignedStride(uint32_t width, uint32_t bytesPerPixel,
                                            uint32_t alignBytes, uint32_t &outStride) {
    outStride = 0;
    if (width == 0 || bytesPerPixel == 0 || alignBytes == 0) {
        return false;
    }
    const uint64_t rawBytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(bytesPerPixel);
    const uint64_t rem      = rawBytes % alignBytes;
    const uint64_t aligned  = (rem == 0) ? rawBytes : (rawBytes + (alignBytes - rem));
    if (aligned > 0xFFFFFFFFULL) {
        return false;
    }
    outStride = static_cast<uint32_t>(aligned);
    return true;
}

bool DisplayModeTable::addMode(uint32_t width, uint32_t height, uint32_t refresh16_16,
                               bool isNative, bool isDefault, const EdidDetailedTiming *timing) {
    if (fCount >= kMaxDisplayModes || width == 0 || height == 0 || width > 16384U || height > 16384U) {
        return false;
    }

    uint32_t stride = 0;
    if (!computeAlignedStride(width, 4U, kGen12StrideAlign, stride)) {
        return false;
    }

    // Avoid duplicate (width, height, refresh)
    for (size_t i = 0; i < fCount; ++i) {
        if (fModes[i].width == width && fModes[i].height == height &&
            fModes[i].refresh16_16 == refresh16_16) {
            return true;
        }
    }

    DisplayModeDesc &m = fModes[fCount];
    m = {};
    m.modeId       = static_cast<uint32_t>(fCount + 1U);
    m.width        = width;
    m.height       = height;
    m.refresh16_16 = (refresh16_16 != 0) ? refresh16_16 : kDefaultRefresh16_16;
    m.bytesPerRow  = stride;
    m.isNative     = isNative;
    m.isDefault    = isDefault;
    m.isSafe       = true;
    if (timing && timing->valid) {
        m.detailedTiming = *timing;
    }

    fCount++;
    return true;
}

void DisplayModeTable::addScaledLaptopModes(uint32_t nativeWidth, uint32_t nativeHeight,
                                            uint32_t refresh16_16) {
    struct ScaledPreset {
        uint32_t w;
        uint32_t h;
    };
    static constexpr ScaledPreset kPresets[] = {
        {1680U, 945U},
        {1600U, 900U},
        {1440U, 810U},
        {1366U, 768U},
        {1280U, 720U},
        {960U,  540U},
    };
    const uint32_t hz = (refresh16_16 != 0U) ? refresh16_16 : kDefaultRefresh16_16;
    for (const auto &p : kPresets) {
        if (p.w <= nativeWidth && p.h <= nativeHeight &&
            !(p.w == nativeWidth && p.h == nativeHeight)) {
            (void)addMode(p.w, p.h, hz, false, false, nullptr);
        }
    }
}

bool DisplayModeTable::buildFromEdid(const EdidInfo &edid) {
    clear();
    if (!edid.valid || edid.timingCount == 0) {
        return false;
    }

    for (size_t i = 0; i < edid.timingCount; ++i) {
        const auto &t = edid.timings[i];
        if (!t.valid || t.interlaced) {
            continue;
        }
        const uint32_t hz = IntelXeEDID::computeRefreshHz16_16(t);
        addMode(t.hActive, t.vActive, hz, (i == 0), (i == 0), &t);
    }

    return fCount > 0;
}

bool DisplayModeTable::buildFromHardwareSnapshot(const DisplayEngineSnapshot &snap) {
    clear();
    if (snap.planeWidth.status != ParamStatus::Ok ||
        snap.planeHeight.status != ParamStatus::Ok ||
        snap.planeWidth.value == 0 || snap.planeHeight.value == 0) {
        return false;
    }
    return addMode(snap.planeWidth.value, snap.planeHeight.value,
                   kDefaultRefresh16_16, true, true, nullptr);
}

const DisplayModeDesc *DisplayModeTable::at(size_t idx) const {
    if (idx >= fCount) {
        return nullptr;
    }
    return &fModes[idx];
}

const DisplayModeDesc *DisplayModeTable::findById(uint32_t modeId) const {
    for (size_t i = 0; i < fCount; ++i) {
        if (fModes[i].modeId == modeId) {
            return &fModes[i];
        }
    }
    return nullptr;
}

const DisplayModeDesc *DisplayModeTable::defaultMode() const {
    for (size_t i = 0; i < fCount; ++i) {
        if (fModes[i].isDefault) {
            return &fModes[i];
        }
    }
    return (fCount > 0) ? &fModes[0] : nullptr;
}

} // namespace IntelXe
