# IntelXe — Project Roadmap (Tiger Lake Gen12 / Xe-LP)

Target platform:
- **GPU:** Intel UHD Graphics Xe-LP Gen12 (`8086:9a78`, `rev 01`, Subsystem `103c:87fe`)
- **CPU:** Intel Core i3-1115G4 (Tiger Lake-U, 8 GB RAM, x86_64)
- **Panel:** Built-in eDP 1920×1080
- **OS:** macOS Sequoia 15.x (OpenCore)
- **Development / CI:** Linux CachyOS x86_64 (local Mach-O object verification & host tests) + GitHub Actions `macos-15-intel` (native KEXT linking & KPI audit)

---

## Current Baseline (Implemented & Verified on Linux + macOS CI)

| Subsystem | Files | Implementation | Static / Unit Verification | Hardware Validation |
|---|---|---|---|---|
| PCI & BAR0/BAR2 Discovery | `IntelXePCI.*`, `IntelXeConstants.hpp` | Done | Mach-O + `kmutil` KPI pass | Not tested on physical macOS |
| Read-only MMIO & Snapshot | `IntelXeMMIO.*`, `IntelXeRegisters.hpp` | Done (RO) | Mach-O + `test_framebuffer` | Not tested on physical macOS |
| Power Well / PPS / CDCLK Diagnostics | `IntelXePowerWell.*`, `IntelXePPS.*`, `IntelXeDisplayDiagnostics.*` | Done (RO) | `test_power_pps` | Not tested on physical macOS |
| EDID & DisplayModeTable | `IntelXeEDID.*`, `IntelXeDisplayMode.*` | Done | `test_edid`, `test_framebuffer` | Not tested on physical macOS |
| AUX Protocol Abstractions | `IntelXeAUX.*` | Done (HW disabled) | `test_aux` (9/9) | Not tested on physical macOS |
| GPU Memory, GGTT & Surface Manager | `IntelXeGGTT.*`, `IntelXeMemoryManager.*`, `IntelXeSurfaceManager.*` | Done (HW PTE disabled) | `test_memory` (4/4) | Not tested on physical macOS |
| Stage A: Display Engine Topology | `IntelXeDisplayTopology.*` | Done (RO/SW model) | `test_display_pipeline` | Not tested on physical macOS |
| Stage B: DPCD & Link Training | `IntelXeDPCD.*` | Done (HW AUX disabled) | `test_display_pipeline` | Not tested on physical macOS |
| Stage C: Combo PHY & DDI Model | `IntelXePHY.*` | Done (HW MMIO disabled) | `test_display_pipeline` | Not tested on physical macOS |
| Stage D: Display Pipeline State Machine | `IntelXeDisplayPipeline.*` | Done (rollback verified) | `test_display_pipeline` | Not tested on physical macOS |
| Stage E: First Hardware Scanout (SW/Opt-In) | `IntelXeAUX.*`, `IntelXeGGTT.*`, `IntelXeSurfaceManager.*`, `IntelXeDisplayPipeline.*` | Done (opt-in gated) | `test_hardware_scanout` (3/3) | Not tested on physical macOS |
| Stage E.1: Hardware Activation Safety Audit | `IntelXeMMIO.*`, `IntelXeAUX.*`, `IntelXeGGTT.*`, `IntelXeDisplayPipeline.*`, `IntelXeFramebuffer.cpp` | Done (RW split, W1C, GOP reserve, fault latch, saved-state rollback) | `test_hardware_scanout`, `test_display_pipeline` | Not tested on physical macOS |
| Stage E.2: Live Diag & GOP Scanout | `IntelXeDiag.kext`, `IntelXeGopScanout.*`, `IntelXePCI.cpp` | Done (minimal `PLANE_SURF_A` switch, PTE verify, safe restore) | `test_gop_scanout` (3/3) | **Level 3 RO confirmed on HP 87FE (Sequoia 15.8):** `8086:9a78`, `XRGB8888`, Linear, `1920x1080`, `stride=120`, `GOP_PTE0=0x7C800001`; opt-in scanout pending manual test |
| IOFramebuffer & Display Engine | `IntelXeFramebuffer.*`, `IntelXeDisplayEngine.*`, `IntelXeDisplayMode.*`, `IntelXePHY.*`, `IntelXePPS.*` | Done (default-on HW scanout, live AUX EDID + fallback, Pipe Scaler, 64/128/256 cursor, PWM backlight, VBL DSL phase, PM wake) | `test_framebuffer`, `test_aux`, `test_edid`, `test_power_pps`, `test_display_pipeline`, macOS CI `kmutil` KPI pass | Pending physical macOS test |
| 4-Level 48-bit PPGTT & 1 GB MM | `IntelXePPGTT.*`, `IntelXeMemoryManager.*`, `IntelXeGGTT.*` | Done (4 GB 4-level PPGTT, 4 KB granularity, guard pages, 1024 objs, 1 GB budget, GGTT rollback) | `test_ppgtt_4k`, `test_memory`, `test_gop_scanout`, macOS CI | Pending physical macOS test |
| Thread-Safe Execlists, Arena & UserClient | `IntelXeCommandSubmit.*`, `IntelXeUserClient.*`, `Shared/IntelXeRcsBatchValidation.hpp`, `Shared/IntelXeBcsBatchValidation.hpp` | Done (`IOLock`, 16 MB PPGTT Arena, PPGTT `BB_START` + inline fallback, Selectors 9/10/11, 512 client surfaces, RCS/GPGPU/BCS validators, GPU timestamps) | `test_gen12_pipeline`, MSVC `/W4 /WX`, macOS CI | Pending physical macOS test |
| IOAcceleratorFamily2 & Metal Bridge | `IntelXeAccelerator.*` | Done (default-on for all TGL-LP IDs with `-intelxe_off`/`-intelxe_ro`/`-intelxe_noaccel` safety gates, `newUserClient` bridge routing, PM wake, 3.5 GB VA) | macOS CI + `kmutil` KPI resolution | Pending physical macOS test |
| Gen12 Shader IR, MSL Compiler, AIR Decoder & Metal Driver | `IntelXeShaderIR.*`, `IntelXeMslFrontend.*`, `IntelXeAirBitcodeReader.*`, `IntelXeGen12Isa.*`, `IntelXeGen12Pipeline.*`, `IntelXeShaderCompiler.*`, `IntelXeMTLDevice.mm` | Done (SSA IR, MSL VS/FS/CS compiler, LLVM AIR/MTLB bitstream reader, Gen12 EU ISA + SWSB, indexed 3D/GPGPU/BCS, `MTLEvent`/`MTLSharedEvent`/`MTLFence`) | `test_shader_compiler`, `test_air_bitcode`, `test_gen12_pipeline`, macOS CI `IntelXeMTLDriver.bundle` | Pending physical macOS test |

---

## Nearest Major Milestone
**First Hardware Display Output (Stage E)** — Bring up a verified, read-only-validated Display Pipeline (Stage A–D) and perform the first controlled linear/tiled `1920x1080` `XRGB8888` diagnostic scanout on the built-in eDP panel (`8086:9a78`) on macOS Sequoia.

---

## Roadmap (Stages A–J)

### Stage A — Display Engine Architecture & Hardware State
- **Goal:** Full Tiger Lake Gen12 Display Engine topology and hardware state model (Pipe A/B/C, Primary/Cursor/Sprite Planes, Transcoder A/B/C, DDI A/B/C, DPLL0/1/4 clock abstraction, Power Well / CDCLK / PPS dependencies, eDP panel state, and integration with `IntelXeSurfaceManager` / `IntelXeGGTT`).
- **Dependencies:** `IntelXeMMIO`, `IntelXePowerWell`, `IntelXePPS`, `IntelXeDisplayDiagnostics`, `IntelXeSurfaceManager`, `IntelXeGGTT`.
- **Completion Criteria:**
  - Topology and per-unit state structures implemented (`IntelXeDisplayTopology`).
  - Read-only hardware state decoding and validation against TGL-U constraints.
  - Unit tests covering pipe/plane/transcoder/DDI/PLL binding, format/stride constraints, and invalid topologies.
  - Clean Mach-O compilation and macOS KEXT linking.

### Stage B — eDP, AUX, Panel Detection & Link Training
- **Goal:** Complete eDP sink discovery and link training state machine (DPCD parser, link rate & lane count negotiation, enhanced framing, training pattern / CR / EQ sequence, DEFER/NACK/timeout recovery, PPS integration).
- **Dependencies:** Stage A, `IntelXeAUX`, `IntelXeEDID`, `IntelXePPS`.
- **Completion Criteria:**
  - `IntelXeDPCD` capability decoder & `IntelXeLinkTraining` state machine implemented and unit-tested with mock AUX/DPCD.
  - Hardware AUX transactions remain gated until register/power/recovery paths are verified on physical hardware.

### Stage C — Combo PHY & DDI Initialization
- **Goal:** Tiger Lake Combo PHY (PHY A/B/C) and DDI buffer abstraction, power well & clock dependencies, voltage swing / pre-emphasis tables, readiness checks, and safe error handling.
- **Dependencies:** Stage A, Stage B, `IntelXePowerWell`, `IntelXeDisplayDiagnostics`.
- **Completion Criteria:**
  - `IntelXePHY` model with TGL-U Combo PHY/DDI mapping, prerequisite validation, and mock tests.
  - No blind PHY MMIO writes; hardware mutation paths explicitly gated.

### Stage D — Hardware Display Pipeline
- **Goal:** Centralized `IntelXeDisplayPipeline` orchestrating Pipe -> Transcoder -> DDI -> PHY -> DPLL -> Surface/GGTT -> Plane -> eDP link with preconditions, timeout, recovery, and cleanup paths.
- **Dependencies:** Stages A, B, C, `IntelXeGGTT`, `IntelXeMemoryManager`, `IntelXeSurfaceManager`.
- **Completion Criteria:**
  - Full state machine with deterministic rollback on failure at any stage.
  - Integration tests covering happy path (mocked) and failure/recovery at each pipeline stage.

### Stage E — First Hardware Scanout *(Primary Milestone)*
- **Goal:** First diagnostic image (`1920x1080` `XRGB8888`, solid/geometric test pattern) rendered via `IntelXeHardwareDisplayBackend` on physical Tiger Lake eDP without kernel panic or GPU hang.
- **Dependencies:** Stage D + physical macOS Sequoia test machine (OpenCore) to read live MMIO/GGTT/PAT baseline and validate hardware writes step-by-step.
- **Completion Criteria:**
  - Confirmed GGTT PTE write & TLB flush.
  - Confirmed eDP link up (`CR` + `EQ` pass).
  - Confirmed `PLANE_SURF_A` / `PLANE_STRIDE_A` / `PLANE_SIZE_A` / `PLANE_CTL_A` scanout visible on eDP.

### Stage F — Display Integration & Modesetting
- **Goal:** Full `IOFramebuffer` / `IOGraphicsFamily` / WindowServer integration: real modesetting, VBL interrupts, double buffering / page flipping, cursor plane, sleep/wake, display PM.
- **Dependencies:** Stage E.
- **Completion Criteria:** Stable macOS desktop / WindowServer output, mode switching, and sleep/wake recovery on hardware.

### Stage G — GPU Core Initialization
- **Goal:** GT initialization, engine discovery (`RCS0`, `BCS0`, `VCS0`), GPU capabilities, interrupt infrastructure, context management, and GT power dependencies.
- **Dependencies:** Stage F (stable display).
- **Completion Criteria:** Read-only GT discovery verified on hardware; engines initialized without hang.

### Stage H — GPU Command Submission
- **Goal:** Ring buffers, batch buffers, fences, synchronization, completion interrupts, hang detection, and recovery.
- **Dependencies:** Stage G, `IntelXeMemoryManager`, `IntelXeGGTT`.
- **Completion Criteria:** Minimal no-op / MI_STORE_DATA_IMM test command buffer submitted and completed with fence verification.

### Stage I — GPU Acceleration
- **Goal:** Blitter (`BCS0`) 2D copy/fill, basic `RCS0` render operations, `IOSurface` interop, synchronization with display surfaces.
- **Dependencies:** Stage H.
- **Completion Criteria:** Hardware-accelerated 2D blits and `IOSurface` display updates.

### Stage J — Metal Integration Research & Implementation
- **Goal:** Investigate and prototype Apple private graphics stack (`IOAcceleratorFamily2` / `IOGPUFamily` / Metal plugin ABI / NIR-to-Gen12 EU ISA compiler).
- **Dependencies:** Stage I.
- **Completion Criteria:** Documented private ABI & shader compilation architecture; prototype `IOAccelerator` user-client.

---

## Current Blockers
1. **No physical macOS Sequoia / Tiger Lake test hardware** available in the development environment (Linux CachyOS + GitHub Actions `macos-15-intel` cannot load kexts into XNU or access `8086:9a78` MMIO/eDP).
2. **Unconfirmed live hardware state:** `PAT_INDEX` firmware configuration, UEFI GOP `BDSM`/GGTT reservation, live `CDCLK`/`DPLL`/`Combo PHY` register values.
