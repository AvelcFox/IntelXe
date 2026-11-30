#pragma once

#include <cstdint>
#include <vector>

namespace IntelXe::Gen12 {

// Intel Gen12 (Tiger Lake / Xe-LP) 128-bit EU instruction encoding
struct EuInstruction {
    uint32_t dw0 = 0;
    uint32_t dw1 = 0;
    uint32_t dw2 = 0;
    uint32_t dw3 = 0;
};

// Gen12 EU opcodes (bits 6:0 of DW0)
constexpr uint32_t kEuOpIllegal = 0x00U;
constexpr uint32_t kEuOpMov     = 0x61U;
constexpr uint32_t kEuOpAdd     = 0x40U;
constexpr uint32_t kEuOpMul     = 0x41U;
constexpr uint32_t kEuOpNop     = 0x60U;
constexpr uint32_t kEuOpSend    = 0x31U;

// Gen12 (Xe-LP / Tiger Lake) SFIDs (Mesa gen_enums.h)
constexpr uint32_t kSfidNull        = 0x0U;
constexpr uint32_t kSfidSampler     = 0x2U;
constexpr uint32_t kSfidRenderCache = 0x5U; // GEN_SFID_RENDER_CACHE (DP_RC)
constexpr uint32_t kSfidUrb         = 0x6U; // GEN_SFID_URB

// Gen12 64-byte RENDER_SURFACE_STATE (Tiger Lake PRM Vol 2d)
struct RenderSurfaceState {
    uint32_t dw[16] {};
};

RenderSurfaceState buildRenderSurfaceStateBGRA8(uint64_t gpuVa, uint32_t width,
                                                uint32_t height, uint32_t pitchBytes);

// Assemble Gen12 (Xe-LP / Tiger Lake) EU ISA kernels into exact 128-bit instruction streams
std::vector<uint32_t> assembleGen12PassThroughVs();
std::vector<uint32_t> assembleGen12SolidColorPs(float r = 0.25f, float g = 0.75f,
                                                float b = 1.0f, float a = 1.0f);
std::vector<uint32_t> assembleGen12TexturedCompositePs();

} // namespace IntelXe::Gen12
