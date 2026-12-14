#pragma once

#include <stdint.h>

namespace IntelXe {

// Confirmed on target hardware via Linux sysfs (/sys/bus/pci/devices/0000:00:02.0)
constexpr uint16_t kIntelVendorId           = 0x8086;
constexpr uint16_t kTglLpGt2DeviceId        = 0x9A78; // Tiger Lake-LP GT2 [UHD Graphics G4]
constexpr uint16_t kHpSubsystemVendorId     = 0x103C;
constexpr uint16_t kHp15sSubsystemDeviceId  = 0x87FE;

// Full Tiger Lake-LP Gen12 (Xe-LP) PCI Device ID family
constexpr uint16_t kTglLpDeviceIds[] = {
    0x9A78, // Core i3-1115G4 (UHD Graphics G4, primary verified profile)
    0x9A40, // Tiger Lake-LP GT2
    0x9A49, // Iris Xe Graphics (80/96 EU)
    0x9A59, // Tiger Lake-LP
    0x9A60, // Tiger Lake-H / UP3
    0x9A68, // Tiger Lake-H / UP3
    0x9A70, // Tiger Lake-UP3 GT2
    0x9AC0, // Tiger Lake-LP GT1
    0x9AC9, // Tiger Lake-LP GT1
    0x9AD9, // Tiger Lake-LP GT2
    0x9AF8, // Tiger Lake-LP GT2
};

inline bool isSupportedTglDeviceId(uint16_t deviceId) {
    for (uint16_t id : kTglLpDeviceIds) {
        if (id == deviceId) {
            return true;
        }
    }
    return false;
}

// PCI Configuration Space Offsets (Intel Tiger Lake EDS / Linux i915)
constexpr uint8_t  kPciRegGgc               = 0x50;   // Graphics Control (MGGC0): GMS / GGMS
constexpr uint8_t  kPciRegBdsm              = 0x5C;   // Base of Data Stolen Memory (32-bit, bits 31:20)
constexpr uint8_t  kPciBar0Offset           = 0x10;   // GTTMMADR (16 MB: 0..8 MB MMIO, 8..16 MB GGTT)
constexpr uint8_t  kPciBar2Offset           = 0x18;   // GMADR / Aperture (256 MB)

// Expected BAR0 (GTTMMADR, 16 MB) layout on Tiger Lake-LP (Gen12 PRM):
//   0 .. 2 MB  : MMIO Registers
//   2 .. 8 MB  : Reserved (do not access)
//   8 .. 16 MB : Global GTT (GGTT, 8 MB)
constexpr uint64_t kExpectedGttmmadrSize    = 16ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMmioRegionSize          = 2ULL * 1024ULL * 1024ULL;  // 0..2 MB
constexpr uint64_t kMmioReservedStart       = 2ULL * 1024ULL * 1024ULL;  // 2..8 MB reserved
constexpr uint64_t kGgttOffset              = 8ULL * 1024ULL * 1024ULL;  // 8..16 MB GGTT
constexpr uint64_t kGgttSize                = 8ULL * 1024ULL * 1024ULL;
constexpr uint64_t kExpectedGmadrSize       = 256ULL * 1024ULL * 1024ULL;

// Emergency disable boot-args & opt-in diagnostic overrides
constexpr const char *kBootArgDisable       = "-intelxe_off";
constexpr const char *kBootArgNoFb          = "-intelxe_nofb";
constexpr const char *kBootArgHwScanout     = "-intelxe_hw_scanout";
constexpr const char *kBootArgReadOnly      = "-intelxe_ro";
constexpr const char *kBootArgNoAccel       = "-intelxe_noaccel";
constexpr const char *kBootArgDiagPattern   = "-intelxe_diag_pattern";

// IOAccelerator::newUserClient type to open IntelXeUserClient via acceleratorPort (sandbox-compatible)
constexpr uint32_t kIntelXeAccelBridgeUserClientType = 0x58450001U;

} // namespace IntelXe
