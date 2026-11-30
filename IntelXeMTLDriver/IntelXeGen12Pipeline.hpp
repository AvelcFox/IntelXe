#pragma once

#include <cstdint>
#include <cstddef>
#include <vector>

namespace IntelXe::Gen12 {

// Gen12 (Tiger Lake-LP GT2) MI / 3D / BLT command opcodes
constexpr uint32_t kMiNoop                  = 0x00000000U;
constexpr uint32_t kMiBatchBufferEnd        = (0x0AU << 23);
constexpr uint32_t kMiFlushDw               = (0x26U << 23) | 3U;
constexpr uint32_t kPipelineSelect3D        = 0x69040000U | (3U << 8) | 0U; // 3D pipeline
constexpr uint32_t kPipelineSelectGPGPU     = 0x69040000U | (3U << 8) | 1U;
constexpr uint32_t kPipeControl             = 0x7A000004U; // 6 DW total (length = 4)
constexpr uint32_t kStateBaseAddress        = 0x61010014U; // Gen12 22 DW
constexpr uint32_t k3DStateVfTopology       = 0x784B0000U;
constexpr uint32_t k3DStateVertexBuffers    = 0x78080003U;
constexpr uint32_t k3DStateVertexElements   = 0x78090001U;
constexpr uint32_t k3DStateVs               = 0x78100007U;
constexpr uint32_t k3DStateClip             = 0x78120002U;
constexpr uint32_t k3DStateSf               = 0x78130002U;
constexpr uint32_t k3DStateSbe              = 0x781F0004U;
constexpr uint32_t k3DStateWm               = 0x78140000U;
constexpr uint32_t k3DStatePs               = 0x7820000AU; // Gen12.0 (Tiger Lake): 12 DW
constexpr uint32_t k3DStatePsExtra          = 0x784F0000U;
constexpr uint32_t k3DStateViewportSfClip   = 0x78210000U;
constexpr uint32_t k3DStateBlendPointers    = 0x78240000U;
constexpr uint32_t k3DStateBindingTablePs   = 0x782A0000U;
constexpr uint32_t k3DStateUrbVs            = 0x78300000U;
constexpr uint32_t k3DStateUrbHs            = 0x78310000U;
constexpr uint32_t k3DStateUrbDs            = 0x78320000U;
constexpr uint32_t k3DStateUrbGs            = 0x78330000U;
constexpr uint32_t k3DStateDepthBuffer      = 0x78050006U;
constexpr uint32_t k3DStateRaster           = 0x78500003U;
constexpr uint32_t k3DPrimitive             = 0x7B000005U;

// Stage M: Fixed 64 KB 48-bit PPGTT 3D State & EU ISA Heap sub-region offsets
constexpr uint32_t kHeapSurfaceStateOffset     = 0x0000U; // 16 KB: Binding table + RENDER_SURFACE_STATE
constexpr uint32_t kHeapDynamicStateOffset     = 0x4000U; // 16 KB: SF_CLIP_VIEWPORT + BLEND_STATE
constexpr uint32_t kHeapInstructionOffset      = 0x8000U; // 16 KB: Gen12 EU ISA binaries (VS/PS)
constexpr uint32_t kHeapGeneralStateOffset     = 0xC000U; // 16 KB: Vertex buffers & constants
constexpr uint32_t kBindingTableOffset         = 0x0000U;
constexpr uint32_t kRt0SurfaceStateOffset      = 0x0040U;
constexpr uint32_t kSfClipViewportOffset       = 0x0000U;
constexpr uint32_t kBlendStateOffset           = 0x0040U;
constexpr uint32_t kVsKernelOffset             = 0x0000U;
constexpr uint32_t kPsSolidKernelOffset        = 0x0100U;
constexpr uint32_t kPsCompositeKernelOffset    = 0x0200U;

// Gen12 Blitter (BCS0) opcodes
constexpr uint32_t kXyFastColorBlt          = (2U << 29) | (0x44U << 22) | (16U - 2U);
constexpr uint32_t kXyFastCopyBlt           = (2U << 29) | (0x42U << 22) | (10U - 2U);

// Minimal Gen12 EU ISA shader kernel descriptor
enum class BuiltinShaderKind : uint32_t {
    PassThroughVS = 0,
    SolidColorPS  = 1,
    TexturedQuadPS = 2,
    AlphaCompositePS = 3,
};

struct CompiledGen12Shader {
    BuiltinShaderKind kind = BuiltinShaderKind::SolidColorPS;
    std::vector<uint32_t> euInstructions; // 128-bit (4 DW) aligned Gen12 EU ISA
    uint32_t grfCount = 8;
    uint32_t dispatchWidth = 16; // SIMD16
};

class Gen12BatchBuilder {
public:
    void clear() { fDwords.clear(); }
    void emit(uint32_t dw) { fDwords.push_back(dw); }
    void emit64(uint64_t qw) {
        fDwords.push_back(static_cast<uint32_t>(qw & 0xFFFFFFFFULL));
        fDwords.push_back(static_cast<uint32_t>(qw >> 32));
    }

    void emitPipelineSelect3D();
    void emitPipeControlFlush(uint64_t writeGpuVa = 0, uint32_t immediateVal = 0);
    void emitStateBaseAddress(uint64_t generalBase, uint64_t surfaceBase,
                              uint64_t dynamicBase, uint64_t instructionBase);
    void emitUrbDefaultPartitioning();
    void emitStatePointers(uint32_t sfClipViewportOff, uint32_t blendStateOff, uint32_t psBindingTableOff);
    void emitNullDepthBuffer();
    void emitViewportAndRasterDefaults(uint32_t width, uint32_t height);
    void emitVertexBuffers(uint64_t vertexBufGpuVa, uint32_t strideBytes, uint32_t totalBytes);
    void emitVertexElementsFloat4();
    void emitShaderStages(uint64_t vsKernelOffset, uint64_t psKernelOffset, bool enableEuDispatch);
    void emitDrawPrimitive(uint32_t vertexCount, uint32_t instanceCount,
                           uint32_t startVertex, uint32_t topology);
    void emitFastColorFill(uint64_t dstGpuVa, uint32_t pitchBytes,
                           uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t bgra);
    void emitFastCopyBlit(uint64_t srcGpuVa, uint32_t srcPitch, uint32_t srcX, uint32_t srcY,
                          uint64_t dstGpuVa, uint32_t dstPitch, uint32_t dstX, uint32_t dstY,
                          uint32_t w, uint32_t h);
    void emitBatchEnd();

    const uint32_t *data() const { return fDwords.data(); }
    size_t dwordCount() const { return fDwords.size(); }
    size_t byteSize() const { return fDwords.size() * sizeof(uint32_t); }

private:
    std::vector<uint32_t> fDwords;
};

// Compile Metal AIR / function metadata into a Gen12 EU ISA kernel
CompiledGen12Shader compileMetalFunctionToGen12(const char *funcName, bool isFragment);

} // namespace IntelXe::Gen12
