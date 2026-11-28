#pragma once

#include <stdint.h>

namespace IntelXe {

// Confirmed on target hardware via Linux sysfs (/sys/bus/pci/devices/0000:00:02.0)
constexpr uint16_t kIntelVendorId           = 0x8086;
constexpr uint16_t kTglLpGt2DeviceId        = 0x9A78; // Tiger Lake-LP GT2 [UHD Graphics G4]
constexpr uint16_t kHpSubsystemVendorId     = 0x103C;
constexpr uint16_t kHp15sSubsystemDeviceId  = 0x87FE;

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

// Emergency disable boot-args & opt-in hardware scanout boot-arg
constexpr const char *kBootArgDisable       = "-intelxe_off";
constexpr const char *kBootArgNoFb          = "-intelxe_nofb";
constexpr const char *kBootArgHwScanout     = "-intelxe_hw_scanout";

} // namespace IntelXe
