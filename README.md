# IntelXe

Experimental macOS Sequoia 15.x display & graphics driver for **Intel Tiger Lake-LP GT2 (Gen12 / Xe-LP)**.

## Confirmed Target Hardware (HP Laptop, Core i3-1115G4)
- **PCI Device:** `8086:9a78` (`rev 01`), Subsystem `103c:87fe`, Class `0x030000`
- **BAR0 (`GTTMMADR`, `0x10`):** `0x6000000000`, 16 MB (0..8 MB MMIO, 8..16 MB GGTT)
- **BAR2 (`GMADR`, `0x18`):** `0x4000000000`, 256 MB (Aperture)
- **eDP Panel (`card1-eDP-1`):** `1920x1080`

## Current Stage: 2.1 — PCI Discovery PoC
- `IntelXePCI` (`IOService` matching `IOPCIDevice` `0x9a788086`)
- Read-only identification (`Vendor`, `Device`, `Revision`, `Subsystem`, `Class`)
- BAR0 & BAR2 inspection via `getDeviceMemoryWithRegister`
- Stolen memory config (`GGC 0x50`, `BDSM 0x5C`) logging
- Emergency disable boot-arg: `-intelxe_off`

## Build (Linux Mach-O Object Verification)
```bash
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=clang++
cmake --build build
```

Final `MH_KEXT_BUNDLE` linking requires Apple `ld64 -kext` (via `osxcross` or macOS Xcode/CLT).
