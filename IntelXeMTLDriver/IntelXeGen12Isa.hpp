#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "IntelXeShaderIR.hpp"

namespace IntelXe::Gen12 {

// Intel Gen12 (Tiger Lake / Xe-LP) 128-bit EU instruction encoding
struct EuInstruction {
    uint32_t dw0 = 0;
    uint32_t dw1 = 0;
    uint32_t dw2 = 0;
    uint32_t dw3 = 0;
};

// Gen12 EU opcodes (bits 6:0 of DW0) - Tiger Lake PRM / Mesa xe.json
constexpr uint32_t kEuOpIllegal = 0x00U;
constexpr uint32_t kEuOpSync    = 0x01U;
constexpr uint32_t kEuOpIf      = 0x22U;
constexpr uint32_t kEuOpElse    = 0x24U;
constexpr uint32_t kEuOpEndif   = 0x25U;
constexpr uint32_t kEuOpWhile   = 0x27U;
constexpr uint32_t kEuOpBreak   = 0x28U;
constexpr uint32_t kEuOpSend    = 0x31U;
constexpr uint32_t kEuOpMath    = 0x38U;
constexpr uint32_t kEuOpAdd     = 0x40U;
constexpr uint32_t kEuOpMul     = 0x41U;
constexpr uint32_t kEuOpMad     = 0x5BU;
constexpr uint32_t kEuOpNop     = 0x60U;
constexpr uint32_t kEuOpMov     = 0x61U;
constexpr uint32_t kEuOpSel     = 0x62U;
constexpr uint32_t kEuOpAnd     = 0x65U;
constexpr uint32_t kEuOpOr      = 0x66U;
constexpr uint32_t kEuOpXor     = 0x67U;
constexpr uint32_t kEuOpShr     = 0x68U;
constexpr uint32_t kEuOpShl     = 0x69U;
constexpr uint32_t kEuOpAsr     = 0x6AU;
constexpr uint32_t kEuOpCmp     = 0x70U;

// Gen12 (Xe-LP / Tiger Lake) SFIDs (Mesa gen_enums.h)
constexpr uint32_t kSfidNull          = 0x0U;
constexpr uint32_t kSfidSampler       = 0x2U;
constexpr uint32_t kSfidGateway       = 0x3U;
constexpr uint32_t kSfidRenderCache   = 0x5U; // GEN_SFID_RENDER_CACHE (DP_RC)
constexpr uint32_t kSfidUrb           = 0x6U; // GEN_SFID_URB
constexpr uint32_t kSfidThreadSpawner = 0x7U; // GEN_SFID_THREAD_SPAWNER (TS - GPGPU EOT)
constexpr uint32_t kSfidDataCache0    = 0xAU; // GEN_SFID_DATAPORT_DATA_CACHE_0
constexpr uint32_t kSfidDataCache1    = 0xCU; // GEN_SFID_DATAPORT_DATA_CACHE_1 (Untyped RW)

// Gen12 Math function control (bits 35:32)
constexpr uint32_t kMathFcInv  = 1U;
constexpr uint32_t kMathFcLog  = 2U;
constexpr uint32_t kMathFcExp  = 3U;
constexpr uint32_t kMathFcSqrt = 4U;
constexpr uint32_t kMathFcRsq  = 5U;
constexpr uint32_t kMathFcSin  = 6U;
constexpr uint32_t kMathFcCos  = 7U;
constexpr uint32_t kMathFcFdiv = 9U;
constexpr uint32_t kMathFcPow  = 10U;

// Gen12 Surface formats (Tiger Lake PRM Vol 2d)
constexpr uint32_t kSurfFmtR32G32B32A32Float = 0x000U;
constexpr uint32_t kSurfFmtR16G16B16A16Float = 0x080U;
constexpr uint32_t kSurfFmtB8G8R8A8Unorm     = 0x0C0U;
constexpr uint32_t kSurfFmtR8G8B8A8Unorm     = 0x0C7U;
constexpr uint32_t kSurfFmtR32Float          = 0x0E4U;
constexpr uint32_t kSurfFmtR32Uint           = 0x0E5U;
constexpr uint32_t kSurfFmtR8Unorm           = 0x140U;
constexpr uint32_t kSurfFmtRaw               = 0x1FFU;

// Gen12 64-byte RENDER_SURFACE_STATE (Tiger Lake PRM Vol 2d)
struct RenderSurfaceState {
    uint32_t dw[16] {};
};

// Gen12 16-byte SAMPLER_STATE (Tiger Lake PRM Vol 2d)
struct SamplerState {
    uint32_t dw[4] {};
};

enum class SamplerFilter : uint8_t {
    Nearest = 0,
    Linear = 1,
};

enum class SamplerAddressMode : uint8_t {
    Wrap = 0,
    Mirror = 1,
    Clamp = 2,
    ClampBorder = 4,
};

RenderSurfaceState buildRenderSurfaceStateBGRA8(uint64_t gpuVa, uint32_t width,
                                                uint32_t height, uint32_t pitchBytes);

RenderSurfaceState buildRenderSurfaceState2D(uint64_t gpuVa, uint32_t width,
                                             uint32_t height, uint32_t pitchBytes,
                                             uint32_t surfaceFormat);

RenderSurfaceState buildBufferSurfaceState(uint64_t gpuVa, uint32_t byteSize);

SamplerState buildSamplerState(SamplerFilter minFilter, SamplerFilter magFilter,
                               SamplerAddressMode addrU, SamplerAddressMode addrV);

// Assemble Gen12 (Xe-LP / Tiger Lake) EU ISA kernels into exact 128-bit instruction streams
std::vector<uint32_t> assembleGen12PassThroughVs();
std::vector<uint32_t> assembleGen12SolidColorPs(float r = 0.25f, float g = 0.75f,
                                                float b = 1.0f, float a = 1.0f);
std::vector<uint32_t> assembleGen12TexturedCompositePs();

struct IsaLoweringResult {
    std::vector<uint32_t> instructions; // 4 DWORDs per 128-bit EU instruction
    uint32_t grfCount = 16;
    uint32_t dispatchWidth = 8; // 8 (SIMD8) or 16 (SIMD16)
    uint32_t samplerCount = 0;
    uint32_t bindingTableCount = 1;
    bool valid = false;
    std::string error;
};

// Lowers an optimized SSA IrFunction into Gen12 EU ISA with automatic SWSB dependency annotation.
IsaLoweringResult compileIrToGen12Isa(const IrFunction &fn);

// Lightweight disassembler / validator helpers for host unit testing and diagnostics.
uint32_t decodeEuOpcode(const uint32_t *inst4Dw);
uint32_t decodeEuSwsb(const uint32_t *inst4Dw);
bool decodeEuSendEot(const uint32_t *inst4Dw);
std::string disassembleGen12Isa(const std::vector<uint32_t> &dwords);

} // namespace IntelXe::Gen12
