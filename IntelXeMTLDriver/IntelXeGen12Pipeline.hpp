#pragma once

#include <cstdint>
#include <cstddef>
#include <vector>

namespace IntelXe::Gen12 {

// Gen12 (Tiger Lake-LP GT2) MI / 3D / GPGPU / BLT command opcodes
constexpr uint32_t kMiNoop                  = 0x00000000U;
constexpr uint32_t kMiBatchBufferEnd        = (0x0AU << 23);
constexpr uint32_t kMiFlushDw               = 0x13000002U; // 4 DW (no post-sync write)
constexpr uint32_t kPipelineSelect3D        = 0x69040300U; // 3D pipeline
constexpr uint32_t kPipelineSelectGPGPU     = 0x69040302U; // GPGPU pipeline (matches validator)
constexpr uint32_t kMediaVfeState           = 0x70000007U; // 9 DW
constexpr uint32_t kMediaCurbeLoad          = 0x70010002U; // 4 DW
constexpr uint32_t kMediaIdLoad             = 0x70020002U; // 4 DW
constexpr uint32_t kMediaStateFlush         = 0x70040000U; // 2 DW
constexpr uint32_t kGpgpuWalker             = 0x7105000DU; // 15 DW
constexpr uint32_t kPipeControl             = 0x7A000004U; // 6 DW total (length = 4)
constexpr uint32_t kStateBaseAddress        = 0x61010014U; // Gen12 22 DW
constexpr uint32_t k3DStateVfTopology       = 0x784B0000U;
constexpr uint32_t k3DStateVertexBuffers    = 0x78080003U;
constexpr uint32_t k3DStateVertexElements   = 0x78090001U;
constexpr uint32_t k3DStateIndexBuffer      = 0x780A0003U; // 5 DW
constexpr uint32_t k3DStateVs               = 0x78100007U;
constexpr uint32_t k3DStateClip             = 0x78120002U;
constexpr uint32_t k3DStateSf               = 0x78130002U;
constexpr uint32_t k3DStateSbe              = 0x781F0004U;
constexpr uint32_t k3DStateWm               = 0x78140000U;
constexpr uint32_t k3DStatePs               = 0x7820000AU; // Gen12.0 (Tiger Lake): 12 DW
constexpr uint32_t k3DStatePsExtra          = 0x784F0000U;
constexpr uint32_t k3DStateViewportSfClip   = 0x78210000U;
constexpr uint32_t k3DStateBlendPointers    = 0x78240000U;
constexpr uint32_t k3DStateBindingTableVs   = 0x78260000U;
constexpr uint32_t k3DStateBindingTablePs   = 0x782A0000U;
constexpr uint32_t k3DStateSamplerPtrsVs    = 0x782B0000U;
constexpr uint32_t k3DStateSamplerPtrsPs    = 0x782F0000U;
constexpr uint32_t k3DStateUrbVs            = 0x78300000U;
constexpr uint32_t k3DStateUrbHs            = 0x78310000U;
constexpr uint32_t k3DStateUrbDs            = 0x78320000U;
constexpr uint32_t k3DStateUrbGs            = 0x78330000U;
constexpr uint32_t k3DStateClearParams      = 0x78040001U; // 3 DW
constexpr uint32_t k3DStateDepthBuffer      = 0x78050006U; // 8 DW
constexpr uint32_t k3DStateStencilBuffer    = 0x78060004U; // 6 DW
constexpr uint32_t k3DStateHierDepthBuf     = 0x78070003U; // 5 DW
constexpr uint32_t k3DStateRaster           = 0x78500003U;
constexpr uint32_t k3DStateWmDepthStencil   = 0x78480002U;
constexpr uint32_t k3DPrimitive             = 0x7B000005U;

// Stage M / Full Driver: 64 KB 48-bit PPGTT 3D State & EU ISA Heap sub-region offsets
constexpr uint32_t kHeapSurfaceStateOffset     = 0x0000U; // 16 KB: Binding table + RENDER_SURFACE_STATE
constexpr uint32_t kHeapDynamicStateOffset     = 0x4000U; // 16 KB: SF_CLIP_VIEWPORT + BLEND_STATE + SAMPLER_STATE
constexpr uint32_t kHeapInstructionOffset      = 0x8000U; // 16 KB: Gen12 EU ISA binaries (VS/PS/CS)
constexpr uint32_t kHeapGeneralStateOffset     = 0xC000U; // 16 KB: Vertex buffers & constants
constexpr uint32_t kBindingTableOffset         = 0x0000U;
constexpr uint32_t kRt0SurfaceStateOffset      = 0x0040U;
constexpr uint32_t kSfClipViewportOffset       = 0x0000U;
constexpr uint32_t kBlendStateOffset           = 0x0040U;
constexpr uint32_t kCcViewportOffset           = 0x00C0U;
constexpr uint32_t kScissorRectOffset          = 0x0100U;
constexpr uint32_t kSamplerTableOffset         = 0x0200U;
constexpr uint32_t kInterfaceDescOffset        = 0x0400U;
constexpr uint32_t kVsKernelOffset             = 0x0000U;
constexpr uint32_t kPsSolidKernelOffset        = 0x0100U;
constexpr uint32_t kPsCompositeKernelOffset    = 0x0200U;

// Gen12 Blitter (BCS0) opcodes
constexpr uint32_t kXyFastColorBlt          = (2U << 29) | (0x44U << 22) | (16U - 2U);
constexpr uint32_t kXyFastCopyBlt           = (2U << 29) | (0x42U << 22) | (10U - 2U);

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
    uint32_t dispatchWidth = 16; // SIMD16 (PS) or SIMD8 (VS/CS)
};

struct VertexBufferDesc {
    uint32_t index = 0;
    uint64_t gpuVa = 0;
    uint32_t strideBytes = 16;
    uint32_t sizeBytes = 0;
};

struct VertexElementDesc {
    uint32_t bufferIndex = 0;
    uint32_t byteOffset = 0;
    uint32_t surfaceFormat = 0x000U; // 0x000=R32G32B32A32_FLOAT, 0x040=R32G32B32_FLOAT, 0x085=R32G32_FLOAT
    uint32_t compCount = 4;          // 1..4
};

// Gen12 32-byte INTERFACE_DESCRIPTOR_DATA (8 DW) for GPGPU_WALKER
struct InterfaceDescriptorData {
    uint32_t dw[8] {};
};

InterfaceDescriptorData buildInterfaceDescriptorData(uint64_t kernelStartOffset,
                                                     uint32_t curbeReadLength32B,
                                                     uint32_t bindingTableOffset,
                                                     uint32_t bindingTableEntryCount,
                                                     uint32_t threadsPerGroup);

class Gen12BatchBuilder {
public:
    void clear() { fDwords.clear(); }
    void emit(uint32_t dw) { fDwords.push_back(dw); }
    void emit64(uint64_t qw) {
        fDwords.push_back(static_cast<uint32_t>(qw & 0xFFFFFFFFULL));
        fDwords.push_back(static_cast<uint32_t>(qw >> 32));
    }

    void emitPipelineSelect3D();
    void emitPipelineSelectGpgpu();
    void emitPipeControlFlush(uint64_t writeGpuVa = 0, uint32_t immediateVal = 0);
    void emitStateBaseAddress(uint64_t generalBase, uint64_t surfaceBase,
                              uint64_t dynamicBase, uint64_t instructionBase);
    void emitStateBaseAddressSized(uint64_t generalBase, uint32_t generalPages,
                                   uint64_t surfaceBase,
                                   uint64_t dynamicBase, uint32_t dynamicPages,
                                   uint64_t instructionBase, uint32_t instructionPages);
    void emitUrbDefaultPartitioning();
    void emitStatePointers(uint32_t sfClipViewportOff, uint32_t blendStateOff, uint32_t psBindingTableOff);
    void emitSamplerStatePointers(uint32_t psSamplerOff, uint32_t vsSamplerOff = 0, bool emitVs = false);
    void emitVsBindingTablePointer(uint32_t vsBindingTableOff);
    void emitNullDepthBuffer();
    void emitDepthBuffer2D(uint64_t depthGpuVa, uint32_t width, uint32_t height, uint32_t pitchBytes);
    void emitDepthStencilState(bool depthTestEnable, bool depthWriteEnable, uint32_t depthCompareOp);
    void emitRasterState(uint32_t cullMode, bool frontClockwise, bool wireframe);
    void emitBlendState(uint32_t blendStateOff, bool alphaBlendEnable);
    void emitViewportAndRasterDefaults(uint32_t width, uint32_t height);
    void emitVertexBuffers(uint64_t vertexBufGpuVa, uint32_t strideBytes, uint32_t totalBytes);
    void emitVertexBufferList(const VertexBufferDesc *vbs, uint32_t count);
    void emitVertexElementsFloat4();
    void emitVertexElementList(const VertexElementDesc *ves, uint32_t count);
    void emitIndexBuffer(uint64_t indexGpuVa, uint32_t byteSize, bool isUint32);
    void emitShaderStages(uint64_t vsKernelOffset, uint64_t psKernelOffset, bool enableEuDispatch);
    void emitShaderStagesEx(uint64_t vsKernelOffset, uint64_t psKernelOffset,
                            uint32_t vsUrbReadLen, uint32_t varyingCount,
                            bool psUsesSampler, bool enableEuDispatch);
    void emitDrawPrimitive(uint32_t vertexCount, uint32_t instanceCount,
                           uint32_t startVertex, uint32_t topology);
    void emitDrawIndexedPrimitive(uint32_t indexCount, uint32_t instanceCount,
                                  uint32_t startIndex, int32_t baseVertex, uint32_t topology);
    void emitGpgpuDispatch(uint32_t interfaceDescOffset, uint32_t curbeOffset,
                           uint32_t curbeBytes, uint32_t groupX, uint32_t groupY,
                           uint32_t groupZ, uint32_t simdWidth = 8U);
    void emitFastColorFill(uint64_t dstGpuVa, uint32_t pitchBytes,
                           uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t bgra);
    void emitFastCopyBlit(uint64_t srcGpuVa, uint32_t srcPitch, uint32_t srcX, uint32_t srcY,
                          uint64_t dstGpuVa, uint32_t dstPitch, uint32_t dstX, uint32_t dstY,
                          uint32_t w, uint32_t h);
    void emitBcsFlushDw();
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
