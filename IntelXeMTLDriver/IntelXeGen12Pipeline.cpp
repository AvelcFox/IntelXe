#include "IntelXeGen12Pipeline.hpp"

#include <cstring>

namespace IntelXe::Gen12 {

void Gen12BatchBuilder::emitPipelineSelect3D() {
    emit(kPipelineSelect3D);
}

void Gen12BatchBuilder::emitPipeControlFlush(uint64_t writeGpuVa, uint32_t immediateVal) {
    // Gen12 PIPE_CONTROL: CS Stall (bit 20) + Render Target Cache Flush (bit 12)
    // + DC Flush (bit 5) + Post-Sync Write Immediate (bits 15:14 = 1) if writeGpuVa != 0
    uint32_t flags = (1U << 20) | (1U << 12) | (1U << 5);
    if (writeGpuVa != 0) {
        flags |= (1U << 14);
    }
    emit(kPipeControl);
    emit(flags);
    emit64(writeGpuVa);
    emit(immediateVal);
    emit(0U);
}

void Gen12BatchBuilder::emitStateBaseAddress(uint64_t generalBase, uint64_t surfaceBase,
                                             uint64_t dynamicBase, uint64_t instructionBase) {
    constexpr uint64_t kModifyEnable = 1ULL;
    constexpr uint64_t kMocsIndexPte = 1ULL; // Tiger Lake MOCS#1: PTE-derived cache policy
    constexpr uint64_t kBaseAddressFlags = kModifyEnable | (kMocsIndexPte << 4U);
    emit(kStateBaseAddress);
    emit64(generalBase | kBaseAddressFlags);     // DW1-2: General State Base + MOCS + Modify Enable
    emit(static_cast<uint32_t>(kMocsIndexPte << 16U)); // DW3: Stateless Data Port Access MOCS
    emit64(surfaceBase | kBaseAddressFlags);     // DW4-5: Surface State Base + MOCS
    emit64(dynamicBase | kBaseAddressFlags);    // DW6-7: Dynamic State Base + MOCS
    emit64(kBaseAddressFlags);                  // DW8-9: Null Indirect Object Base + MOCS
    emit64(instructionBase | kBaseAddressFlags);// DW10-11: Instruction Base + MOCS
    emit(0x00004001U);              // DW12: General State Buffer Size (4 pages + ModifyEnable)
    emit(0x00004001U);              // DW13: Dynamic State Buffer Size (4 pages + ModifyEnable)
    emit(0x00000001U);              // DW14: Indirect Object Buffer Size
    emit(0x00004001U);              // DW15: Instruction Buffer Size (4 pages + ModifyEnable)
    emit64(0ULL);                   // DW16-17: Bindless Surface State Base
    emit(0U);                       // DW18: Bindless Surface State Size
    emit64(0ULL);                   // DW19-20: Bindless Sampler State Base
    emit(0U);                       // DW21: Bindless Sampler State Size
}

void Gen12BatchBuilder::emitUrbDefaultPartitioning() {
    // 3DSTATE_URB_VS..GS
    emit(k3DStateUrbVs);
    emit((2U << 25) | (1U << 16) | 64U);
    emit(k3DStateUrbHs);
    emit(4U << 25);
    emit(k3DStateUrbDs);
    emit(4U << 25);
    emit(k3DStateUrbGs);
    emit(4U << 25);

    // Gen12 mandatory push constant allocations (0 = disabled, full URB for VS/PS)
    emit(0x79120000U); emit(0U); // 3DSTATE_PUSH_CONSTANT_ALLOC_VS
    emit(0x79130000U); emit(0U); // 3DSTATE_PUSH_CONSTANT_ALLOC_HS
    emit(0x79140000U); emit(0U); // 3DSTATE_PUSH_CONSTANT_ALLOC_DS
    emit(0x79150000U); emit(0U); // 3DSTATE_PUSH_CONSTANT_ALLOC_GS
    emit(0x79160000U); emit(0U); // 3DSTATE_PUSH_CONSTANT_ALLOC_PS

    // Gen12: disable separate binding table pool so PS uses SurfaceStateBaseAddress
    emit(0x79190002U); emit(0U); emit(0U); emit(0U); // 3DSTATE_BINDING_TABLE_POOL_ALLOC
}

void Gen12BatchBuilder::emitStatePointers(uint32_t sfClipViewportOff,
                                          uint32_t blendStateOff,
                                          uint32_t psBindingTableOff) {
    emit(k3DStateViewportSfClip);
    emit(sfClipViewportOff & 0xFFFFFFC0U);

    emit(k3DStateBlendPointers);
    emit((blendStateOff & 0xFFFFFFC0U) | 1U);

    emit(k3DStateBindingTablePs);
    emit(psBindingTableOff & 0x0000FFE0U);

    emit(0x78230000U); // 3DSTATE_VIEWPORT_STATE_POINTERS_CC
    emit(0x00C0U);

    emit(0x780F0000U); // 3DSTATE_SCISSOR_STATE_POINTERS
    emit(0x0100U);

    emit(0x784D0000U); // 3DSTATE_PS_BLEND
    emit(0U);
}

void Gen12BatchBuilder::emitNullDepthBuffer() {
    emit(k3DStateDepthBuffer);
    emit(7U << 29); // SURFTYPE_NULL
    emit(0U);
    emit(0U);
    emit(0U);
    emit(0U);
    emit(0U);
    emit(0U);
}

void Gen12BatchBuilder::emitViewportAndRasterDefaults(uint32_t width, uint32_t height) {
    (void)width;
    (void)height;
    // 3DSTATE_CLIP: ClipEnable=1, APIMode=D3D/Metal [0..1]
    emit(k3DStateClip);
    emit(0x00000000U);
    emit(1U << 31);
    emit(0x00000000U);

    // 3DSTATE_SF DW1: ViewportTransformEnable is bit 1 on Gen12.
    emit(k3DStateSf);
    emit(1U << 1);
    emit(0x00000000U);
    emit(0x00000000U);

    // 3DSTATE_RASTER: FrontWinding=CCW, CullMode=None, FillMode=Solid
    emit(k3DStateRaster);
    emit(0x00000000U);
    emit(0x00000000U);
    emit(0x00000000U);
    emit(0x00000000U);

    // 3DSTATE_WM: leave ForceThreadDispatchEnable in Normal mode (00b).
    // EU dispatch is controlled by the shader-stage state, not forced through WM.
    emit(k3DStateWm);
    emit(0x00000000U);

    // 3DSTATE_WM_DEPTH_STENCIL (4 DW, opcode 0x78480002): depth/stencil test disabled
    emit(0x78480002U);
    emit(0x00000000U);
    emit(0x00000000U);
    emit(0x00000000U);

    // 3DSTATE_VF_INSTANCING (3 DW, opcode 0x78490001): instancing disabled on VE 0
    emit(0x78490001U);
    emit(0x00000000U);
    emit(0x00000000U);

    // 3DSTATE_VF_SGVS (2 DW, opcode 0x784A0000): system-generated values disabled
    emit(0x784A0000U);
    emit(0x00000000U);

    // 3DSTATE_PRIMITIVE_REPLICATION (3 DW): single-view ReplicaMask=1
    emit(0x786C0001U);
    emit(0x00000000U);
    emit(1U << 16);

    // 3DSTATE_VF_STATISTICS (1 DW): enable vertex/PS counters
    emit(0x780B0001U);

    // Disable unused geometry stages cleanly (HS, TE, DS, GS, STREAMOUT)
    emit(0x781B0005U); emit(0U); emit(0U); emit(0U); emit(0U); emit(0U); emit(0U); // 3DSTATE_HS (7 DW)
    emit(0x781C0003U); emit(0U); emit(0U); emit(0U); emit(0U);                     // 3DSTATE_TE (5 DW)
    emit(0x781D0009U); for (int i = 0; i < 10; ++i) emit(0U);                      // 3DSTATE_DS (11 DW)
    emit(0x78110008U); for (int i = 0; i < 9; ++i) emit(0U);                       // 3DSTATE_GS (10 DW)
    emit(0x781E0003U); emit(0U); emit(0U); emit(0U); emit(0U);                     // 3DSTATE_STREAMOUT (5 DW)
    emit(0x780D0000U); emit(0U);                                                   // 3DSTATE_MULTISAMPLE (2 DW)
    emit(0x78180000U); emit(1U);                                                   // 3DSTATE_SAMPLE_MASK (2 DW, mask=1)
}

void Gen12BatchBuilder::emitVertexBuffers(uint64_t vertexBufGpuVa, uint32_t strideBytes, uint32_t totalBytes) {
    // Gen12 3DSTATE_VERTEX_BUFFERS (5 DW: header + 1x 4-DW VERTEX_BUFFER_STATE)
    // DW1: MOCS=1 (bits 22:16), AddressModifyEnable (bit 14), Pitch=strideBytes
    emit(k3DStateVertexBuffers);
    emit((1U << 16) | (1U << 14) | (strideBytes & 0x0FFFU));
    emit64(vertexBufGpuVa);
    emit(totalBytes);
}

void Gen12BatchBuilder::emitVertexElementsFloat4() {
    // Gen12 3DSTATE_VERTEX_ELEMENTS (3 DW: header + 1x 2-DW VERTEX_ELEMENT_STATE)
    emit(k3DStateVertexElements);
    // VB 0, Valid (bit 26), Format = R32G32B32A32_FLOAT (0x000), Offset = 0
    emit((1U << 26));
    // Component 0..3 = VFCOMP_STORE_SRC (1)
    emit((1U << 28) | (1U << 24) | (1U << 20) | (1U << 16));
}

void Gen12BatchBuilder::emitShaderStages(uint64_t vsKernelOffset, uint64_t psKernelOffset, bool enableEuDispatch) {
    // 3DSTATE_VS (9 DW)
    emit(k3DStateVs);
    emit64(vsKernelOffset & ~0x3FULL);
    emit(0U);
    emit64(0ULL); // Scratch space
    emit((2U << 20) | (1U << 11)); // Dispatch GRF Start = 2 (r2..r5), URB Read Len = 1
    emit((63U << 25) | (1U << 1) | (enableEuDispatch ? 1U : 0U)); // Max Threads = 63, VUE OutLen = 1, Enable
    emit(0U);

    // 3DSTATE_SBE (6 DW)
    emit(k3DStateSbe);
    emit((1U << 22) | (1U << 11) | (1U << 4)); // 1 SF attr, URB read len 1, offset 1
    emit(0U);
    emit(0U);
    emit(0U);
    emit(0U);

    // 3DSTATE_PS (12 DW on Gen12.0 Tiger Lake)
    emit(k3DStatePs);
    emit64(psKernelOffset & ~0x3FULL);
    emit(0U);
    emit64(0ULL); // Scratch space
    // DW6: Max Threads per PSD = 63; enable SIMD16 pixel dispatch (bit 1).
    emit((63U << 23) | (1U << 1));
    emit(0U);
    emit64(0ULL); // Kernel Start Pointer 1
    emit64(0ULL); // Kernel Start Pointer 2

    // 3DSTATE_PS_EXTRA (2 DW)
    emit(k3DStatePsExtra);
    emit(enableEuDispatch ? (1U << 31) : 0U); // PixelShaderValid
}

void Gen12BatchBuilder::emitDrawPrimitive(uint32_t vertexCount, uint32_t instanceCount,
                                          uint32_t startVertex, uint32_t topology) {
    // 3DSTATE_VF_TOPOLOGY
    emit(k3DStateVfTopology);
    emit(topology & 0x3FU);

    // 3DPRIMITIVE (7 DW)
    emit(k3DPrimitive);
    emit(0U); // Sequential vertex access
    emit(vertexCount);
    emit(startVertex);
    emit(instanceCount ? instanceCount : 1U);
    emit(0U); // Start instance
    emit(0U); // Base vertex location
}

void Gen12BatchBuilder::emitFastColorFill(uint64_t dstGpuVa, uint32_t pitchBytes,
                                          uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                          uint32_t bgra) {
    // Gen12 XY_FAST_COLOR_BLT (16 DW)
    emit(kXyFastColorBlt);
    emit((3U << 19) | (pitchBytes & 0xFFFFU)); // 32bpp RGBA/BGRA
    emit((y << 16) | (x & 0xFFFFU));
    emit(((y + h) << 16) | ((x + w) & 0xFFFFU));
    emit64(dstGpuVa);
    emit(0U); // DW6: MOCS / Tile
    emit(bgra);
    emit(bgra);
    emit(bgra);
    emit(bgra);
    emit(0U); // DW11
    emit(0U); // DW12
    emit(0U); // DW13
    emit(0U); // DW14
    emit(0U); // DW15
}

void Gen12BatchBuilder::emitFastCopyBlit(uint64_t srcGpuVa, uint32_t srcPitch,
                                         uint32_t srcX, uint32_t srcY,
                                         uint64_t dstGpuVa, uint32_t dstPitch,
                                         uint32_t dstX, uint32_t dstY,
                                         uint32_t w, uint32_t h) {
    // Gen12 XY_FAST_COPY_BLT (10 DW)
    emit(kXyFastCopyBlt);
    emit((3U << 24) | (dstPitch & 0xFFFFU)); // 32bpp
    emit((dstY << 16) | (dstX & 0xFFFFU));
    emit(((dstY + h) << 16) | ((dstX + w) & 0xFFFFU));
    emit64(dstGpuVa);
    emit((srcY << 16) | (srcX & 0xFFFFU));
    emit(srcPitch & 0xFFFFU);
    emit64(srcGpuVa);
}

void Gen12BatchBuilder::emitBatchEnd() {
    emit(kMiBatchBufferEnd);
    if ((fDwords.size() & 1U) != 0U) {
        emit(kMiNoop);
    }
}

CompiledGen12Shader compileMetalFunctionToGen12(const char *funcName, bool isFragment) {
    CompiledGen12Shader out {};
    out.dispatchWidth = 16;
    out.grfCount = 8;

    if (!isFragment) {
        out.kind = BuiltinShaderKind::PassThroughVS;
    } else if (funcName && (std::strstr(funcName, "composite") || std::strstr(funcName, "blend") ||
                            std::strstr(funcName, "layer") || std::strstr(funcName, "window"))) {
        out.kind = BuiltinShaderKind::AlphaCompositePS;
    } else if (funcName && (std::strstr(funcName, "tex") || std::strstr(funcName, "sample") ||
                            std::strstr(funcName, "blit") || std::strstr(funcName, "copy"))) {
        out.kind = BuiltinShaderKind::TexturedQuadPS;
    } else {
        out.kind = BuiltinShaderKind::SolidColorPS;
    }

    // Minimal valid Gen12 EU ISA (128-bit instruction packets):
    // 1) nop (opcode 0x60)
    // 2) send (opcode 0x31) EOT to Render Target / URB with valid SWSB
    // Keeps EU thread termination clean when dispatched on RCS0.
    out.euInstructions = {
        0x00000060U, 0x00000000U, 0x00000000U, 0x00000000U, // nop
        0x00040031U, 0x00000000U, 0x00000000U, 0x04000000U, // send (EOT)
    };
    return out;
}

} // namespace IntelXe::Gen12
