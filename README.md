# IntelXe

**Experimental Intel Xe-LP graphics driver for macOS Sequoia 15.x**

IntelXe is an independent research project exploring a native graphics stack for **Intel Tiger Lake-LP Gen12 / Xe-LP integrated graphics** on macOS. The initial target is the built-in eDP display on an HP laptop with an Intel Core i3-1115G4.

The project includes a kernel extension, an experimental IOFramebuffer implementation, GPU memory and command-submission components, and an early user-space Metal driver prototype.

> **Development status: experimental / bring-up.** A test image has been displayed on the physical panel through the project's framebuffer work. This is an important hardware milestone, but it does **not** yet mean that the display driver is stable across the full macOS session, that WindowServer integration is complete, or that GPU acceleration and Metal workloads work end to end.

---

## Target platform

| Component | Target |
|---|---|
| Laptop | HP laptop |
| CPU | Intel Core i3-1115G4 (Tiger Lake-U) |
| iGPU | Intel UHD Graphics Xe-LP, Gen12 |
| PCI ID | `8086:9A78` (revision `01`) |
| Subsystem ID | `103C:87FE` |
| Display | Internal eDP panel, 1920 × 1080 |
| Graphics memory aperture | BAR2 / GMADR, 256 MiB on the target machine |
| MMIO / GGTT aperture | BAR0 / GTTMMADR, 16 MiB on the target machine |
| OS target | macOS Sequoia 15.x, x86_64 |
| Development host | Linux (CachyOS) |
| Native build / audit | GitHub Actions `macos-15-intel` |

Hardware addresses and firmware state can vary between boots and configurations; the values above describe the current test machine, not universal constants.

## Current status

### Confirmed on the physical target

- macOS Sequoia 15.8 boots on the target HP laptop.
- The diagnostic KEXT has loaded into the running XNU kernel and matched the Intel GPU at PCI ID `8086:9A78`.
- BAR0 was mapped read-only and live Display Engine / eDP / GOP state was inspected.
- The firmware GOP configuration was decoded as a 1920 × 1080 XRGB8888 linear framebuffer.
- A test image has been displayed on the physical panel through the project's framebuffer path.
- The current test output has been observed only while the relevant KEXT remains loaded; unloading it ends that test state.

### Implemented in the repository

- Full Tiger Lake-LP Gen12 PCI ID family matching (`0x9A78`, `0x9A40`, `0x9A49`, `0x9A59`, `0x9A60`, `0x9A68`, `0x9A70`, `0x9AC0`, `0x9AC9`, `0x9AD9`, `0x9AF8`) with default-on hardware scanout and `IOAcceleratorFamily2` plus emergency safety boot-args (`-intelxe_off`, `-intelxe_ro`, `-intelxe_nofb`, `-intelxe_noaccel`, `-intelxe_diag_pattern`).
- MMIO access abstraction with separate read-only and write allowlists, Display Engine topology, live AUX EDID probing with fallback, Pipe Scaler modesetting, 64/128/256 hardware cursor, PWM backlight, `PIPE_DSL_A` VBL alignment, and PM sleep/wake link recovery.
- 4-level 48-bit PPGTT (4 GB virtual address space, 4 KB granularity, lazy PT allocation, guard pages), 1 GB / 1024-object GPU memory manager, and rollback-safe GGTT PTE mapping.
- Thread-safe (`IOLock`) BCS0 + RCS0/GPGPU Execlists command submission with a 16 MB scatter-gather PPGTT Arena, PPGTT `MI_BATCH_BUFFER_START` (with inline GGTT ring fallback), structural RCS/GPGPU and BCS command validators, GPU timestamps (`RCS0_TIMESTAMP`), and `IntelXeUserClient` (512 dynamic surfaces, atomic Arena transactions, BCS command batches).
- `IOAcceleratorFamily2` (`IntelXeAccelerator`) with `newUserClient` bridge routing (`kIntelXeAccelBridgeUserClientType`), `isIdle()`, PM wake hook, and 3.5 GB GPU VA range.
- Full Gen12 shader compiler stack (`IntelXeShaderIR` SSA IR, recursive-descent MSL frontend for VS/FS/CS, LLVM AIR / `MTLB` bitstream reader, Gen12 EU ISA encoder with automatic SWSB dependency insertion).
- Upgraded `IntelXeMTLDriver.bundle` with MSL source compilation (`newLibraryWithSource:`), AIR bitcode decoding, indexed 3D draws, depth/stencil & raster state, GPGPU compute encoding, BCS blits, `MTLEvent`/`MTLSharedEvent`/`MTLFence`, and GPU timestamps.
- Native macOS 15 x86_64 KEXT / Metal bundle build, KPI resolution audit, and host unit test suite (`test_gen12_pipeline`, `test_ppgtt_4k`, `test_shader_compiler`, `test_air_bitcode`, and display/memory tests).

### Not yet demonstrated end to end

- A stable desktop driven by IntelXe throughout a complete macOS login session.
- Reliable display mode changes, sleep/wake, hot-plug, and recovery.
- Fully validated hardware AUX link training and complete display reinitialization.
- Stable GPU engine initialization and command submission on the physical target.
- Correct, complete IOAcceleratorFamily2 compatibility.
- Real Metal shader compilation and execution on the GPU.

A successful compile, KEXT link, KPI audit, or unit test is not proof of runtime compatibility. Likewise, declaring a Metal feature or implementing an Objective-C method does not establish that the corresponding GPU capability works.

## Architecture

The repository is organized around three cooperating parts.

### 1. Kernel driver — `IntelXeFramebuffer.kext`

Located in `IntelXeFramebuffer/`.

Responsibilities include:

- PCI matching and device lifetime.
- BAR mapping and MMIO access.
- Display Engine inspection and display-state modeling.
- EDID, display modes, AUX/DPCD abstractions, and eDP-related logic.
- GOP scanout, GGTT, surface and GPU-memory management.
- The `IOFramebuffer` implementation.
- Experimental accelerator, PPGTT, command-submission, and user-client components.

The current priority is to make the framebuffer lifecycle and macOS display integration reliable before treating the acceleration interfaces as functional.

### 2. Diagnostic KEXT — `IntelXeDiag.kext`

The diagnostic build is produced from a reduced source set and a separate personality plist. It is intended for focused hardware inspection without loading the full graphics stack.

The diagnostic path has been used to read live PCI, MMIO, Display Engine, and GOP state on the physical target. Hardware writes must remain explicitly gated and must never be enabled merely to collect diagnostics.

### 3. User-space Metal prototype — `IntelXeMTLDriver.bundle`

Located in `IntelXeMTLDriver/`.

This is an early exploration of Apple's user-space Metal driver interfaces and Gen12 command generation. It currently contains prototype device, queue, command-buffer, encoder, and pipeline objects.

**It is not a usable Metal driver yet.** Shader translation, command validation, resource management, synchronization, and actual end-to-end GPU execution still require substantial implementation and hardware validation.

## Repository layout

| Path | Purpose |
|---|---|
| `IntelXeFramebuffer/` | Kernel driver, framebuffer, diagnostics, memory and accelerator code |
| `IntelXeMTLDriver/` | Experimental user-space Metal plugin |
| `Shared/` | Shared definitions used by project components |
| `tests/` | Host-side unit and regression tests |
| `scripts/` | Build, audit, and ABI research utilities |
| `tools/` | Small diagnostic and demonstration utilities |
| `.github/workflows/` | Native macOS build and audit workflow |
| `external/MacKernelSDK/` | External kernel headers required by the build |

Some subsystems are prototypes or mock-backed implementations. Consult the code and tests before assuming a component performs real hardware operations.

## Build and verification

### Requirements

- macOS 15.x with Xcode Command Line Tools for native KEXT linking.
- `clang`, `clang++`, `ld`, `xcrun`, `otool`, `nm`, `file`, and `plutil`.
- The Acidanthera MacKernelSDK headers at `external/MacKernelSDK`.
- CMake and Ninja for the host-side object/test workflow.

### Prepare MacKernelSDK

From the repository root:

```bash
mkdir -p external
git clone --depth 1 https://github.com/acidanthera/MacKernelSDK.git external/MacKernelSDK
```

### Native macOS KEXT build

Run on macOS, not Linux:

```bash
chmod +x scripts/build_macos_kext.sh
./scripts/build_macos_kext.sh
```

The script builds the main `IntelXeFramebuffer.kext`, the reduced `IntelXeDiag.kext`, and performs basic Mach-O, plist, and symbol checks. Build artifacts are written to `build/`.

### Host-side CMake build

The CMake target compiles the kernel C++ sources to Mach-O object files using Clang and MacKernelSDK headers. It does **not** produce a loadable KEXT by itself.

```bash
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=clang++
cmake --build build
```

### GitHub Actions

The workflow `.github/workflows/macos-kext-build.yml` runs on `macos-15-intel` and performs native build and static audits. It can be started manually through the repository's Actions tab.

CI validates build artifacts and selected ABI/KPI assumptions. It does not load the KEXT into the physical HP laptop or validate live display/GPU behavior.

## Hardware testing and safety

This project touches kernel-mode code and Intel display/GPU registers. A faulty hardware path can cause a black screen, kernel panic, GPU hang, or loss of the current boot session.

- Keep a known-good, independently bootable EFI backup before testing.
- Keep hardware write paths disabled by default.
- Use read-only diagnostics unless a specific hardware experiment has been reviewed.
- Do not assume that a cleanup callback will run after a panic or hard hang.
- Do not free or reuse a scanout allocation until the hardware is confirmed to have stopped referencing it.
- Treat GGTT reservations, PTE invalidation, cache coherency, and display register sequencing as hardware-specific requirements.
- Test recovery from a separate boot path; do not rely on being able to edit boot arguments from the OpenCore picker.

This repository is for development and research. Do not deploy experimental builds on a machine that cannot be recovered.

## Project direction

The practical order of work is:

1. Stabilize the framebuffer lifecycle and maintain a valid image during normal macOS operation.
2. Complete IOFramebuffer / IOGraphicsFamily integration, including mode handling and display power transitions.
3. Validate GPU memory management and a minimal hardware command-submission path on the target.
4. Implement and verify useful 2D / rendering acceleration.
5. Continue the private Apple graphics ABI and Metal integration research, then validate actual shader execution.

The project deliberately distinguishes **implemented**, **host-tested**, **built on macOS CI**, and **verified on physical hardware**. These are separate levels of evidence.

## License

No project license is currently declared. Unless and until a license is added, all rights are reserved by the copyright holder. Check the licenses of external code and reference implementations before copying or redistributing any of their source.
