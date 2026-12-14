#include "IntelXeGen12Pipeline.hpp"

#include <algorithm>
#include <cstring>

namespace IntelXe::Gen12 {

InterfaceDescriptorData buildInterfaceDescriptorData(uint64_t kernelStartOffset,
                                                     uint32_t curbeReadLength32B,
                                                     uint32_t bindingTableOffset,
                                                     uint32_t bindingTableEntryCount,
                                                     uint32_t threadsPerGroup) {
    InterfaceDescriptorData id {};
    id.dw[0] = static_cast<uint32_t>(kernelStartOffset & 0xFFFFFFC0ULL);
    id.dw[1] = static_cast<uint32_t>((kernelStartOffset >> 32) & 0xFFFFULL);
    id.dw[2] = 0U;
    id.dw[3] = 0U;
    id.dw[4] = (bindingTableOffset & 0xFFFFFFE0U) | (bindingTableEntryCount & 0x1FU);
    id.dw[5] = (curbeReadLength32B & 0xFFFFU);
    id.dw[6] = std::max(1U, std::min(64U, threadsPerGroup)) & 0x3FFU;
    id.dw[7] = 0U;
    return id;
}

void Gen12BatchBuilder::emitPipelineSelect3D() {
    emit(kPipelineSelect3D);
}

void Gen12BatchBuilder::emitPipelineSelectGpgpu() {
    emit(kPipelineSelectGPGPU);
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
    emitStateBaseAddressSized(generalBase, 4U, surfaceBase, dynamicBase, 4U, instructionBase, 4U);
}

void Gen12BatchBuilder::emitStateBaseAddressSized(uint64_t generalBase, uint32_t generalPages,
                                                  uint64_t surfaceBase,
                                                  uint64_t dynamicBase, uint32_t dynamicPages,
                                                  uint64_t instructionBase, uint32_t instructionPages) {
    constexpr uint64_t kModifyEnable = 1ULL;
    constexpr uint64_t kMocsIndexPte = 1ULL; // Tiger Lake MOCS#1: PTE-derived cache policy
    constexpr uint64_t kBaseAddressFlags = kModifyEnable | (kMocsIndexPte << 4U);
    emit(kStateBaseAddress);
    emit64(generalBase | kBaseAddressFlags);     // DW1-2: General State Base + MOCS + Modify Enable
    emit(static_cast<uint32_t>(kMocsIndexPte << 16U)); // DW3: Stateless Data Port Access MOCS
    emit64(surfaceBase | kBaseAddressFlags);     // DW4-5: Surface State Base + MOCS
    emit64(dynamicBase | kBaseAddressFlags);     // DW6-7: Dynamic State Base + MOCS
    emit64(kBaseAddressFlags);                   // DW8-9: Null Indirect Object Base + MOCS
    emit64(instructionBase | kBaseAddressFlags); // DW10-11: Instruction Base + MOCS
    emit(((generalPages & 0xFFFFFU) << 12) | 1U);     // DW12: General State Buffer Size
    emit(((dynamicPages & 0xFFFFFU) << 12) | 1U);     // DW13: Dynamic State Buffer Size
    emit(0x00000001U);                                // DW14: Indirect Object Buffer Size
    emit(((instructionPages & 0xFFFFFU) << 12) | 1U); // DW15: Instruction Buffer Size
    emit64(0ULL);                                // DW16-17: Bindless Surface State Base
    emit(0U);                                    // DW18: Bindless Surface State Size
    emit64(0ULL);                                // DW19-20: Bindless Sampler State Base
    emit(0U);                                    // DW21: Bindless Sampler State Size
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
    emit(kCcViewportOffset);

    emit(0x780F0000U); // 3DSTATE_SCISSOR_STATE_POINTERS
    emit(kScissorRectOffset);

    emit(0x784D0000U); // 3DSTATE_PS_BLEND
    emit(0U);
}

void Gen12BatchBuilder::emitSamplerStatePointers(uint32_t psSamplerOff, uint32_t vsSamplerOff, bool emitVs) {
    emit(k3DStateSamplerPtrsPs);
    emit(psSamplerOff & 0xFFFFFFE0U);
    if (emitVs) {
        emit(k3DStateSamplerPtrsVs);
        emit(vsSamplerOff & 0xFFFFFFE0U);
    }
}

void Gen12BatchBuilder::emitVsBindingTablePointer(uint32_t vsBindingTableOff) {
    emit(k3DStateBindingTableVs);
    emit(vsBindingTableOff & 0x0000FFE0U);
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

void Gen12BatchBuilder::emitDepthBuffer2D(uint64_t depthGpuVa, uint32_t width,
                                          uint32_t height, uint32_t pitchBytes) {
    // 3DSTATE_DEPTH_BUFFER (8 DW): SURFTYPE_2D (1<<29), D32_FLOAT (1<<18), DepthWriteEnable (1<<28)
    const uint32_t w = (width > 0U ? width - 1U : 0U) & 0x3FFFU;
    const uint32_t h = (height > 0U ? height - 1U : 0U) & 0x3FFFU;
    const uint32_t pitch = (pitchBytes > 0U ? pitchBytes - 1U : 0U) & 0x3FFFFU;
    emit(k3DStateDepthBuffer);
    emit((1U << 29) | (1U << 28) | (1U << 18) | pitch);
    emit64(depthGpuVa);
    emit((h << 16) | w);
    emit(0U);
    emit((1U << 16)); // MOCS = 1
    emit(0U);

    // 3DSTATE_HIER_DEPTH_BUFFER (5 DW) disabled
    emit(k3DStateHierDepthBuf);
    emit(0U); emit64(0ULL); emit(0U);

    // 3DSTATE_STENCIL_BUFFER (6 DW) disabled
    emit(k3DStateStencilBuffer);
    emit(0U); emit64(0ULL); emit(0U); emit(0U);

    // 3DSTATE_CLEAR_PARAMS (3 DW): clear depth = 1.0f
    emit(k3DStateClearParams);
    emit(0x3F800000U); // 1.0f
    emit(1U);          // DepthClearValueValid
}

void Gen12BatchBuilder::emitDepthStencilState(bool depthTestEnable, bool depthWriteEnable,
                                              uint32_t depthCompareOp) {
    // 3DSTATE_WM_DEPTH_STENCIL (4 DW)
    // DW1: DepthTestEnable (bit 1), DepthBufferWriteEnable (bit 0), DepthTestFunction [29:27]
    uint32_t dw1 = 0U;
    if (depthTestEnable) {
        dw1 |= (1U << 1) | ((depthCompareOp & 0x7U) << 27);
    }
    if (depthWriteEnable) {
        dw1 |= 1U;
    }
    emit(k3DStateWmDepthStencil);
    emit(dw1);
    emit(0U);
    emit(0U);
}

void Gen12BatchBuilder::emitRasterState(uint32_t cullMode, bool frontClockwise, bool wireframe) {
    // 3DSTATE_RASTER (5 DW):
    // DW1: FrontWinding (bit 20: 0=CW, 1=CCW), CullMode [17:16] (1=None, 2=Front, 3=Back),
    //      FrontFaceFillMode [15:14], BackFaceFillMode [13:12] (0=Solid, 1=Wireframe)
    uint32_t dw1 = (!frontClockwise ? (1U << 20) : 0U) | ((cullMode & 0x3U) << 16);
    if (wireframe) {
        dw1 |= (1U << 14) | (1U << 12);
    }
    emit(k3DStateRaster);
    emit(dw1);
    emit(0U);
    emit(0U);
    emit(0U);
}

void Gen12BatchBuilder::emitBlendState(uint32_t blendStateOff, bool alphaBlendEnable) {
    emit(k3DStateBlendPointers);
    emit((blendStateOff & 0xFFFFFFC0U) | 1U);
    // 3DSTATE_PS_BLEND (2 DW): bit 31 = AlphaBlendEnable, bit 26 = ColorBufferBlendEnable (RT0)
    emit(0x784D0000U);
    emit(alphaBlendEnable ? ((1U << 31) | (1U << 26)) : 0U);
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
    emit(k3DStateWm);
    emit(0x00000000U);

    // 3DSTATE_WM_DEPTH_STENCIL (4 DW): depth/stencil test disabled by default
    emit(k3DStateWmDepthStencil);
    emit(0x00000000U);
    emit(0x00000000U);
    emit(0x00000000U);

    // 3DSTATE_VF_INSTANCING (3 DW): instancing disabled on VE 0
    emit(0x78490001U);
    emit(0x00000000U);
    emit(0x00000000U);

    // 3DSTATE_VF_SGVS (2 DW): system-generated values disabled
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
    VertexBufferDesc vb {};
    vb.index = 0U;
    vb.gpuVa = vertexBufGpuVa;
    vb.strideBytes = strideBytes;
    vb.sizeBytes = totalBytes;
    emitVertexBufferList(&vb, 1U);
}

void Gen12BatchBuilder::emitVertexBufferList(const VertexBufferDesc *vbs, uint32_t count) {
    if (!vbs || count == 0U) {
        return;
    }
    const uint32_t clamped = std::min(count, 16U);
    const uint32_t totalDwords = 1U + clamped * 4U;
    emit(0x78080000U | ((totalDwords - 2U) & 0xFFU));
    for (uint32_t i = 0; i < clamped; ++i) {
        // DW1: VertexBufferIndex [31:26], MOCS=1 [22:16], AddressModifyEnable [14], Pitch [11:0]
        emit(((vbs[i].index & 0x1FU) << 26) | (1U << 16) | (1U << 14) | (vbs[i].strideBytes & 0x0FFFU));
        emit64(vbs[i].gpuVa);
        emit(vbs[i].sizeBytes);
    }
}

void Gen12BatchBuilder::emitVertexElementsFloat4() {
    VertexElementDesc ve {};
    ve.bufferIndex = 0U;
    ve.byteOffset = 0U;
    ve.surfaceFormat = 0x000U; // R32G32B32A32_FLOAT
    ve.compCount = 4U;
    emitVertexElementList(&ve, 1U);
}

void Gen12BatchBuilder::emitVertexElementList(const VertexElementDesc *ves, uint32_t count) {
    if (!ves || count == 0U) {
        return;
    }
    const uint32_t clamped = std::min(count, 16U);
    const uint32_t totalDwords = 1U + clamped * 2U;
    emit(0x78090000U | ((totalDwords - 2U) & 0xFFU));
    for (uint32_t i = 0; i < clamped; ++i) {
        // DW0: BufferIndex [31:27], Valid (bit 26), SourceElementFormat [24:16], SourceElementOffset [11:0]
        emit(((ves[i].bufferIndex & 0x1FU) << 27) | (1U << 26) |
             ((ves[i].surfaceFormat & 0x1FFU) << 16) | (ves[i].byteOffset & 0x0FFFU));
        // Component control: 1=STORE_SRC, 2=STORE_0, 3=STORE_1_FP
        const uint32_t c0 = (ves[i].compCount >= 1U) ? 1U : 2U;
        const uint32_t c1 = (ves[i].compCount >= 2U) ? 1U : 2U;
        const uint32_t c2 = (ves[i].compCount >= 3U) ? 1U : 2U;
        const uint32_t c3 = (ves[i].compCount >= 4U) ? 1U : 3U;
        emit((c0 << 28) | (c1 << 24) | (c2 << 20) | (c3 << 16));
    }
}

void Gen12BatchBuilder::emitIndexBuffer(uint64_t indexGpuVa, uint32_t byteSize, bool isUint32) {
    // 3DSTATE_INDEX_BUFFER (5 DW): IndexFormat [9:8] (1=UINT16, 2=UINT32), MOCS=1 [6:0]
    emit(k3DStateIndexBuffer);
    emit(((isUint32 ? 2U : 1U) << 8) | 1U);
    emit64(indexGpuVa);
    emit(byteSize);
}

void Gen12BatchBuilder::emitShaderStages(uint64_t vsKernelOffset, uint64_t psKernelOffset, bool enableEuDispatch) {
    emitShaderStagesEx(vsKernelOffset, psKernelOffset, 1U, 1U, false, enableEuDispatch);
}

void Gen12BatchBuilder::emitShaderStagesEx(uint64_t vsKernelOffset, uint64_t psKernelOffset,
                                           uint32_t vsUrbReadLen, uint32_t varyingCount,
                                           bool psUsesSampler, bool enableEuDispatch) {
    const uint32_t readLen = std::max(1U, std::min(15U, vsUrbReadLen));
    const uint32_t numAttr = std::max(1U, std::min(8U, varyingCount));
    const uint32_t vueOutLen = 1U + ((numAttr + 1U) / 2U);

    // 3DSTATE_VS (9 DW)
    emit(k3DStateVs);
    emit64(vsKernelOffset & ~0x3FULL);
    emit(0U);
    emit64(0ULL);
    emit((2U << 20) | (readLen << 11)); // Dispatch GRF Start = 2, URB Read Len
    emit((63U << 25) | (vueOutLen << 1) | (enableEuDispatch ? 1U : 0U));
    emit(0U);

    // 3DSTATE_SBE (6 DW)
    emit(k3DStateSbe);
    emit((numAttr << 22) | (vueOutLen << 11) | (1U << 4));
    emit(0U);
    emit(0U);
    emit(0U);
    emit(0U);

    // 3DSTATE_PS (12 DW on Gen12.0 Tiger Lake)
    emit(k3DStatePs);
    emit64(psKernelOffset & ~0x3FULL);
    // DW3: SamplerCount [29:27] = 1 (1..4 samplers) if psUsesSampler, BindingTableEntryCount [25:18]
    emit((psUsesSampler ? (1U << 27) : 0U) | (16U << 18));
    emit64(0ULL);
    // DW6: Max Threads per PSD = 63; enable SIMD16 pixel dispatch (bit 1)
    emit((63U << 23) | (1U << 1));
    // DW7: DispatchGRFStartRegisterForConstantSetupData0 = 2
    emit((2U << 16));
    emit64(0ULL);
    emit64(0ULL);

    // 3DSTATE_PS_EXTRA (2 DW)
    emit(k3DStatePsExtra);
    emit(enableEuDispatch ? (1U << 31) : 0U);
}

void Gen12BatchBuilder::emitDrawPrimitive(uint32_t vertexCount, uint32_t instanceCount,
                                          uint32_t startVertex, uint32_t topology) {
    emit(k3DStateVfTopology);
    emit(topology & 0x3FU);

    emit(k3DPrimitive);
    emit(0U); // Sequential vertex access
    emit(vertexCount);
    emit(startVertex);
    emit(instanceCount ? instanceCount : 1U);
    emit(0U); // Start instance
    emit(0U); // Base vertex location
}

void Gen12BatchBuilder::emitDrawIndexedPrimitive(uint32_t indexCount, uint32_t instanceCount,
                                                 uint32_t startIndex, int32_t baseVertex,
                                                 uint32_t topology) {
    emit(k3DStateVfTopology);
    emit(topology & 0x3FU);

    emit(k3DPrimitive);
    emit(1U << 10); // VertexAccessType = RANDOM (indexed)
    emit(indexCount);
    emit(startIndex);
    emit(instanceCount ? instanceCount : 1U);
    emit(0U);
    emit(static_cast<uint32_t>(baseVertex));
}

void Gen12BatchBuilder::emitGpgpuDispatch(uint32_t interfaceDescOffset, uint32_t curbeOffset,
                                          uint32_t curbeBytes, uint32_t groupX, uint32_t groupY,
                                          uint32_t groupZ, uint32_t simdWidth) {
    emitPipelineSelectGpgpu();

    // MEDIA_VFE_STATE (9 DW)
    emit(kMediaVfeState);
    emit64(0ULL);                         // Scratch space base
    emit((63U << 16) | 16U);              // MaxThreads=63, NumberOfURBEntries=16
    emit(0U);
    emit((1U << 16) | 64U);               // URBEntryAllocationSize=1, CURBEAllocationSize=64
    emit(0U); emit(0U); emit(0U);

    // MEDIA_CURBE_LOAD (4 DW)
    const uint32_t alignedCurbe = (curbeBytes + 31U) & ~31U;
    emit(kMediaCurbeLoad);
    emit(0U);
    emit(alignedCurbe);
    emit(curbeOffset & ~31U);

    // MEDIA_INTERFACE_DESCRIPTOR_LOAD (4 DW)
    emit(kMediaIdLoad);
    emit(0U);
    emit(32U); // 1x 32-byte Interface Descriptor
    emit(interfaceDescOffset & ~31U);

    // GPGPU_WALKER (15 DW)
    const uint32_t simdBits = (simdWidth >= 32U) ? 2U : (simdWidth >= 16U ? 1U : 0U);
    emit(kGpgpuWalker);
    emit(0U);                             // DW1: InterfaceDescriptorOffset = 0
    emit(simdBits << 30);                 // DW2: SIMDSize [31:30]
    emit(0U);                             // DW3: IndirectDataLength
    emit(0U);                             // DW4: IndirectDataStartAddress
    emit(0U);                             // DW5: ThreadWidthCounterMax
    emit(0U);                             // DW6: ThreadHeightCounterMax
    emit(0U);                             // DW7: ThreadDepthCounterMax
    emit(0U);                             // DW8: ThreadGroupIDStartingX
    emit(std::max(1U, groupX));           // DW9: ThreadGroupIDXDimension
    emit(0U);                             // DW10: ThreadGroupIDStartingY
    emit(std::max(1U, groupY));           // DW11: ThreadGroupIDYDimension
    emit(0U);                             // DW12: ThreadGroupIDStartingZ
    emit(std::max(1U, groupZ));           // DW13: ThreadGroupIDZDimension
    emit(0xFFFFFFFFU);                    // DW14: RightExecutionMask

    // MEDIA_STATE_FLUSH (2 DW)
    emit(kMediaStateFlush);
    emit(0U);
}

void Gen12BatchBuilder::emitFastColorFill(uint64_t dstGpuVa, uint32_t pitchBytes,
                                          uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                          uint32_t bgra) {
    emit(kXyFastColorBlt);
    emit((3U << 19) | (pitchBytes & 0xFFFFU));
    emit((y << 16) | (x & 0xFFFFU));
    emit(((y + h) << 16) | ((x + w) & 0xFFFFU));
    emit64(dstGpuVa);
    emit(0U);
    emit(bgra);
    emit(bgra);
    emit(bgra);
    emit(bgra);
    emit(0U); emit(0U); emit(0U); emit(0U); emit(0U);
}

void Gen12BatchBuilder::emitFastCopyBlit(uint64_t srcGpuVa, uint32_t srcPitch,
                                         uint32_t srcX, uint32_t srcY,
                                         uint64_t dstGpuVa, uint32_t dstPitch,
                                         uint32_t dstX, uint32_t dstY,
                                         uint32_t w, uint32_t h) {
    emit(kXyFastCopyBlt);
    emit((3U << 24) | (dstPitch & 0xFFFFU));
    emit((dstY << 16) | (dstX & 0xFFFFU));
    emit(((dstY + h) << 16) | ((dstX + w) & 0xFFFFU));
    emit64(dstGpuVa);
    emit((srcY << 16) | (srcX & 0xFFFFU));
    emit(srcPitch & 0xFFFFU);
    emit64(srcGpuVa);
}

void Gen12BatchBuilder::emitBcsFlushDw() {
    emit(kMiFlushDw);
    emit(0U);
    emit(0U);
    emit(0U);
}

void Gen12BatchBuilder::emitBatchEnd() {
    emit(kMiBatchBufferEnd);
    if ((fDwords.size() & 1U) != 0U) {
        emit(kMiNoop);
    }
}

CompiledGen12Shader compileMetalFunctionToGen12(const char *funcName, bool isFragment) {
    CompiledGen12Shader out {};
    out.dispatchWidth = isFragment ? 16U : 8U;
    out.grfCount = 8U;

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

    out.euInstructions = {
        0x00000060U, 0x00000000U, 0x00000000U, 0x00000000U,
        0x00040031U, 0x00000000U, 0x00000000U, 0x04000000U,
    };
    return out;
}

} // namespace IntelXe::Gen12
