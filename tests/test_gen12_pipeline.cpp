#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "IntelXeMTLDriver/IntelXeGen12Pipeline.hpp"
#include "IntelXeMTLDriver/IntelXeGen12Isa.hpp"
#include "Shared/IntelXeBcsBatchValidation.hpp"
#include "Shared/IntelXeRcsBatchValidation.hpp"
#include "Shared/IntelXeTextureSampling.hpp"

using namespace IntelXe;
using namespace IntelXe::Gen12;

static void testPipeControlEncoding() {
    Gen12BatchBuilder batch;
    batch.emitPipeControlFlush();
    assert(batch.dwordCount() == 6U);
    assert(batch.data()[0] == kPipeControl);
    assert((batch.data()[1] & (1U << 20)) != 0U);
    assert((batch.data()[1] & (1U << 12)) != 0U);
    assert((batch.data()[1] & (1U << 14)) == 0U);

    batch.clear();
    constexpr uint64_t fenceVa = 0x0000123456789000ULL;
    batch.emitPipeControlFlush(fenceVa, 0xA5A55A5AU);
    assert(batch.dwordCount() == 6U);
    assert((batch.data()[1] & (1U << 14)) != 0U);
    assert(batch.data()[2] == static_cast<uint32_t>(fenceVa));
    assert(batch.data()[3] == static_cast<uint32_t>(fenceVa >> 32));
    assert(batch.data()[4] == 0xA5A55A5AU);
}

static void testStateCommandLengths() {
    Gen12BatchBuilder batch;
    batch.emitStateBaseAddress(0x100000ULL, 0x200000ULL, 0x300000ULL, 0x400000ULL);
    assert(batch.dwordCount() == 22U);
    assert(batch.data()[0] == kStateBaseAddress);
    assert(batch.data()[1] == 0x00100011U);
    assert(batch.data()[3] == 0x00010000U);
    assert(batch.data()[4] == 0x00200011U);
    assert(batch.data()[6] == 0x00300011U);
    assert(batch.data()[8] == 0x00000011U);
    assert(batch.data()[10] == 0x00400011U);
    assert(batch.data()[12] == 0x00004001U);
    assert(batch.data()[13] == 0x00004001U);
    assert(batch.data()[14] == 0x00000001U);
    assert(batch.data()[15] == 0x00004001U);
    assert(batch.data()[18] == 0U);
    assert(batch.data()[21] == 0U);

    batch.clear();
    batch.emitViewportAndRasterDefaults(1920U, 1080U);
    assert(batch.dwordCount() == 70U);
    assert(batch.data()[4] == k3DStateSf);
    assert(batch.data()[5] == (1U << 1));
    assert(batch.data()[14] == 0U);
}

static void testVertexAndShaderCommandLengths() {
    Gen12BatchBuilder batch;
    batch.emitVertexBuffers(0x12345000ULL, 16U, 48U);
    assert(batch.dwordCount() == 5U);
    assert(batch.data()[0] == k3DStateVertexBuffers);
    assert(batch.data()[1] == ((1U << 16) | (1U << 14) | 16U));
    assert(batch.data()[2] == 0x12345000U);
    assert(batch.data()[4] == 48U);

    batch.clear();
    batch.emitVertexElementsFloat4();
    assert(batch.dwordCount() == 3U);
    assert(batch.data()[0] == k3DStateVertexElements);

    batch.clear();
    batch.emitShaderStages(kVsKernelOffset, kPsSolidKernelOffset, true);
    assert(batch.dwordCount() == 29U);
    assert(batch.data()[0] == k3DStateVs);
    assert(batch.data()[9] == k3DStateSbe);
    assert(batch.data()[15] == k3DStatePs);
    assert(batch.data()[21] == ((63U << 23) | (1U << 1)));
    assert(batch.data()[27] == k3DStatePsExtra);
    assert(batch.data()[28] == (1U << 31));
}

static void testDrawAndBatchTermination() {
    Gen12BatchBuilder batch;
    batch.emitDrawPrimitive(3U, 1U, 0U, 4U);
    assert(batch.dwordCount() == 9U);
    assert(batch.data()[0] == k3DStateVfTopology);
    assert(batch.data()[2] == k3DPrimitive);
    assert(batch.data()[4] == 3U);

    batch.clear();
    batch.emitBatchEnd();
    assert(batch.dwordCount() == 2U);
    assert(batch.data()[0] == kMiBatchBufferEnd);
    assert(batch.data()[1] == kMiNoop);

    batch.clear();
    batch.emit(0x12345678U);
    batch.emitBatchEnd();
    assert(batch.dwordCount() == 2U);
    assert(batch.data()[1] == kMiBatchBufferEnd);
}

static void testBuiltinIsaShape() {
    const std::vector<uint32_t> vs = assembleGen12PassThroughVs();
    const std::vector<uint32_t> solid = assembleGen12SolidColorPs();
    const std::vector<uint32_t> composite = assembleGen12TexturedCompositePs();
    assert(!vs.empty() && (vs.size() % 4U) == 0U);
    assert(!solid.empty() && (solid.size() % 4U) == 0U);
    assert(!composite.empty() && (composite.size() % 4U) == 0U);
    assert(vs.size() == 40U);
    assert(solid.size() == 20U);
    assert(composite.size() == solid.size());
}

static void testRcsBatchTerminalMarkerHandling() {
    uint32_t payloadWithPad[] = {0x12345678U, kRcsMiBatchBufferEnd, kRcsMiNoop};
    uint32_t payloadWithoutPad[] = {0x12345678U, kRcsMiBatchBufferEnd};
    uint32_t markerAsPayloadData[] = {kRcsMiBatchBufferEnd, 0x12345678U};
    uint32_t markerOnly[] = {kRcsMiBatchBufferEnd, kRcsMiNoop};
    uint32_t payloadCount = 0U;

    assert(getRcsBatchPayloadDwordCount(payloadWithPad, 3U, payloadCount));
    assert(payloadCount == 1U);
    assert(getRcsBatchPayloadDwordCount(payloadWithoutPad, 2U, payloadCount));
    assert(payloadCount == 1U);
    assert(getRcsBatchPayloadDwordCount(markerAsPayloadData, 2U, payloadCount));
    assert(payloadCount == 2U);
    assert(!getRcsBatchPayloadDwordCount(markerOnly, 2U, payloadCount));
    assert(!getRcsBatchPayloadDwordCount(nullptr, 1U, payloadCount));
    assert(!getRcsBatchPayloadDwordCount(payloadWithPad, kRcsMaxBatchDwords + 1U, payloadCount));

    uint32_t ringDwords = 0U;
    assert(getRcsBatchRingDwordCount(1U, 16U, ringDwords));
    assert(ringDwords == 12U);
    assert(getRcsBatchRingDwordCount(2U, 12U, ringDwords));
    assert(ringDwords == 12U);
    assert(!getRcsBatchRingDwordCount(2U, 11U, ringDwords));
    assert(getRcsBatchRingDwordCount(kRcsMaxBatchDwords, kRcsMaxBatchDwords + 16U, ringDwords));
    assert(ringDwords == (kRcsMaxBatchDwords + 10U));
    const uint32_t maxRingNeeded = ringDwords;
    assert(!getRcsBatchRingDwordCount(kRcsMaxBatchDwords, 4096U, ringDwords));
    assert(!getRcsBatchRingDwordCount(kRcsMaxBatchDwords, maxRingNeeded - 1U, ringDwords));
    assert(!getRcsBatchRingDwordCount(0U, 4096U, ringDwords));
}


static void testRcsCommandWhitelist() {
    Gen12BatchBuilder generated;
    generated.emitPipelineSelect3D();
    generated.emitPipeControlFlush();
    generated.emitStateBaseAddress(0x0300C000ULL, 0x03000000ULL,
                                   0x03004000ULL, 0x03008000ULL);
    generated.emitUrbDefaultPartitioning();
    generated.emitStatePointers(0U, 0x40U, 0U);
    generated.emitNullDepthBuffer();
    generated.emitViewportAndRasterDefaults(1920U, 1080U);
    generated.emitVertexBuffers(0x0300C000ULL, 16U, 48U);
    generated.emitVertexElementsFloat4();
    generated.emitShaderStages(kVsKernelOffset, kPsSolidKernelOffset, true);
    generated.emitDrawPrimitive(3U, 1U, 0U, 4U);
    assert(validateRcsBatchCommands(generated.data(),
                                    static_cast<uint32_t>(generated.dwordCount())));

    // Out-of-range General State Base (< 0x01000000 with ModifyEnable=1) must fail.
    const uint32_t badSbaLow[] = {
        Gen12::kStateBaseAddress,
        0x00100011U, 0U, 0x00010000U,
        0x03000011U, 0U, 0x03004011U, 0U,
        0x00000011U, 0U, 0x03008011U, 0U,
        0x00004001U, 0x00004001U, 1U, 0x00004001U,
        0U, 0U, 0U, 0U, 0U, 0U
    };
    assert(!validateRcsBatchCommands(badSbaLow, 22U));

    // Out-of-range Surface State Base (>= 4 GB) must fail.
    const uint32_t badSbaHigh[] = {
        Gen12::kStateBaseAddress,
        0x0300C011U, 0U, 0x00010000U,
        0x00000011U, 1U, 0x03004011U, 0U,
        0x00000011U, 0U, 0x03008011U, 0U,
        0x00004001U, 0x00004001U, 1U, 0x00004001U,
        0U, 0U, 0U, 0U, 0U, 0U
    };
    assert(!validateRcsBatchCommands(badSbaHigh, 22U));

    const uint32_t safeBatch[] = {
        Gen12::kPipelineSelect3D,
        Gen12::kPipeControl,
        (1U << 20) | (1U << 12) | (1U << 5),
        0U, 0U, 0U, 0U,
        Gen12::k3DStateVfTopology, 4U,
        Gen12::k3DPrimitive, 0U, 1024U, 0U, 4U, 0U, 0U
    };
    assert(validateRcsBatchCommands(safeBatch,
                                    static_cast<uint32_t>(sizeof(safeBatch) / sizeof(safeBatch[0]))));

    const uint32_t indexedDrawBatch[] = {
        kRcs3DStateIndexBuffer, 0x02U, 0x10000000U, 0U, 4096U,
        Gen12::k3DPrimitive, (1U << 10), 2048U, 0U, 1U, 0U, 0U
    };
    assert(validateRcsBatchCommands(indexedDrawBatch,
                                    static_cast<uint32_t>(sizeof(indexedDrawBatch) / sizeof(indexedDrawBatch[0]))));

    const uint32_t badIndexBuffer[] = {
        kRcs3DStateIndexBuffer, 0x02U, 0x00080000U, 0U, 4096U
    };
    assert(!validateRcsBatchCommands(badIndexBuffer, 5U));

    // Compiled custom MSL/VS kernels with arbitrary valid offsets are allowed.
    const uint32_t compiledVsKernel[] = {
        Gen12::k3DStateVs, 0x00000300U, 0U, 0U, 0U, 0U,
        0x00100800U, 0x7E000001U, 0U
    };
    assert(validateRcsBatchCommands(compiledVsKernel, 9U));

    // Zero vertex/instance draw must be rejected.
    const uint32_t zeroDraw[] = {
        Gen12::k3DPrimitive, 0U, 0U, 0U, 1U, 0U, 0U
    };
    assert(!validateRcsBatchCommands(zeroDraw, 7U));

    // GPGPU compute workload sequence must pass structural validation.
    const uint32_t gpgpuBatch[] = {
        kRcsPipelineSelectGpgpu,
        kRcsMediaVfeState, 0U, 0U, (64U << 16) | 16U, 0U, 0U, 0U, 0U, 0U,
        kRcsMediaCurbeLoad, 0U, 64U, 0x00000040U,
        kRcsMediaIdLoad, 0U, 32U, 0x00000080U,
        kRcsGpgpuWalker,
            0U, 0x80000000U, 0U, 0U, 0U, 0U, 0U,
            0U, 4U, 0U, 4U, 0U, 1U, 0U,
        kRcsMediaStateFlush, 0U
    };
    assert(validateRcsBatchCommands(gpgpuBatch,
                                    static_cast<uint32_t>(sizeof(gpgpuBatch) / sizeof(gpgpuBatch[0]))));

    const uint32_t registerWrite[] = {0x11000001U, 0x00002000U, 0U};
    assert(!validateRcsBatchCommands(registerWrite, 3U));

    const uint32_t truncatedPacket[] = {Gen12::kStateBaseAddress, 0U, 0U};
    assert(!validateRcsBatchCommands(truncatedPacket, 3U));

    const uint32_t arbitraryPipeControl[] = {
        Gen12::kPipeControl, (1U << 20) | (1U << 12) | (1U << 14),
        0x08000000U, 0U, 0xDEADBEEFU, 0U
    };
    assert(!validateRcsBatchCommands(arbitraryPipeControl, 6U));

    const uint32_t hiddenBatchEnd[] = {Gen12::kPipelineSelect3D, kRcsMiBatchBufferEnd};
    assert(!validateRcsBatchCommands(hiddenBatchEnd, 2U));
}

static void testBcsBatchValidation() {
    const uint32_t validBcs[] = {
        kBcsMiNoop,
        kBcsXyFastColorBlt, (3U << 16) | 7680U, 0U, (1080U << 16) | 1920U,
        0x08000000U, 0U, 0xFF112233U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
        kBcsXyFastCopyBlt, (3U << 16) | 7680U, 0U, (100U << 16) | 100U,
        0x08000000U, 0U, 0U, 7680U, 0x10000000U, 0U,
        kBcsMiFlushDw, 0U, 0U, 0U
    };
    assert(validateBcsBatchCommands(validBcs,
                                    static_cast<uint32_t>(sizeof(validBcs) / sizeof(validBcs[0]))));

    const uint32_t badDstVaBcs[] = {
        kBcsXyFastColorBlt, (3U << 16) | 7680U, 0U, (100U << 16) | 100U,
        0x00100000U, 0U, 0xFFFFFFFFU, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U
    };
    assert(!validateBcsBatchCommands(badDstVaBcs, 16U));

    const uint32_t postSyncFlushDw[] = {
        kBcsMiFlushDw, 0x08000004U, 0U, 0x12345678U
    };
    assert(!validateBcsBatchCommands(postSyncFlushDw, 4U));

    const uint32_t truncatedBcs[] = {kBcsXyFastCopyBlt, 7680U, 0U};
    assert(!validateBcsBatchCommands(truncatedBcs, 3U));

    Gen12BatchBuilder bcsBuilder;
    bcsBuilder.emitFastColorFill(0x08000000ULL, 7680U, 0U, 0U, 1920U, 1080U, 0xFF112233U);
    bcsBuilder.emitFastCopyBlit(0x10000000ULL, 7680U, 0U, 0U, 0x08000000ULL, 7680U, 0U, 0U, 640U, 480U);
    bcsBuilder.emitBcsFlushDw();
    assert(validateBcsBatchCommands(bcsBuilder.data(),
                                    static_cast<uint32_t>(bcsBuilder.dwordCount())));
}

static void testExtendedGen123dAndGpgpuBuilders() {
    Gen12BatchBuilder draw3d;
    draw3d.emitPipelineSelect3D();
    draw3d.emitStateBaseAddressSized(0x0100C000ULL, 16U, 0x01000000ULL,
                                     0x01004000ULL, 16U, 0x01008000ULL, 16U);
    draw3d.emitUrbDefaultPartitioning();
    draw3d.emitStatePointers(kSfClipViewportOffset, kBlendStateOffset, kBindingTableOffset);
    draw3d.emitSamplerStatePointers(kSamplerTableOffset, kSamplerTableOffset, true);
    draw3d.emitVsBindingTablePointer(kBindingTableOffset);
    draw3d.emitDepthBuffer2D(0x14000000ULL, 1920U, 1080U, 7680U);
    draw3d.emitDepthStencilState(true, true, 1U);
    draw3d.emitRasterState(3U, false, false);
    draw3d.emitBlendState(kBlendStateOffset, true);
    const VertexBufferDesc vbs[2] = {
        {0U, 0x10000000ULL, 16U, 4096U},
        {1U, 0x10010000ULL, 8U, 2048U},
    };
    const VertexElementDesc ves[2] = {
        {0U, 0U, 0x000U, 4U},
        {1U, 0U, 0x085U, 2U},
    };
    draw3d.emitVertexBufferList(vbs, 2U);
    draw3d.emitVertexElementList(ves, 2U);
    draw3d.emitIndexBuffer(0x10020000ULL, 4096U, true);
    draw3d.emitShaderStagesEx(0U, 0x200U, 2U, 2U, true, true);
    draw3d.emitDrawIndexedPrimitive(36U, 2U, 0U, 0, 4U);
    draw3d.emitPipeControlFlush();
    assert(validateRcsBatchCommands(draw3d.data(),
                                    static_cast<uint32_t>(draw3d.dwordCount())));

    Gen12BatchBuilder compute;
    compute.emitStateBaseAddressSized(0x0100C000ULL, 16U, 0x01000000ULL,
                                      0x01004000ULL, 16U, 0x01008000ULL, 16U);
    compute.emitGpgpuDispatch(kInterfaceDescOffset, 0U, 64U, 16U, 16U, 1U, 8U);
    compute.emitPipeControlFlush();
    assert(validateRcsBatchCommands(compute.data(),
                                    static_cast<uint32_t>(compute.dwordCount())));
}

static void testTextureSampling() {
    using namespace IntelXe::TextureSampling;
    const uint32_t pixels[] = {0x11223344U, 0x55667788U};
    const auto *bytes = reinterpret_cast<const uint8_t *>(pixels);
    assert(sample(bytes, sizeof(pixels), 2U, 1U, 0.1, 0.5, Filter::Nearest,
                  AddressMode::ClampToEdge, AddressMode::ClampToEdge) == pixels[0]);
    assert(sample(bytes, sizeof(pixels), 2U, 1U, 0.75, 0.5, Filter::Nearest,
                  AddressMode::ClampToEdge, AddressMode::ClampToEdge) == pixels[1]);
    assert(sample(bytes, sizeof(pixels), 2U, 1U, -0.25, 0.5, Filter::Nearest,
                  AddressMode::Repeat, AddressMode::ClampToEdge) == pixels[1]);
    assert(sample(bytes, sizeof(pixels), 2U, 1U, -0.25, 0.5, Filter::Nearest,
                  AddressMode::ClampToZero, AddressMode::ClampToEdge) == 0U);

    const uint32_t ramp[] = {0x00000000U, 0xFFFFFFFFU};
    const uint32_t midpoint = sample(reinterpret_cast<const uint8_t *>(ramp), sizeof(ramp),
                                     2U, 1U, 0.5, 0.5, Filter::Linear,
                                     AddressMode::ClampToEdge, AddressMode::ClampToEdge);
    assert(midpoint == 0x80808080U);

    size_t index = 99U;
    assert(resolveTexelIndex(-1, 4U, AddressMode::MirrorRepeat, index) && index == 0U);
    assert(resolveTexelIndex(4, 4U, AddressMode::MirrorRepeat, index) && index == 3U);
    assert(resolveTexelIndex(-2, 4U, AddressMode::MirrorClampToEdge, index) && index == 1U);
    assert(!resolveTexelIndex(-1, 4U, AddressMode::ClampToBorderColor, index));
    assert(sample(bytes, 1U, 2U, 1U, 0.5, 0.5, Filter::Nearest,
                  AddressMode::ClampToEdge, AddressMode::ClampToEdge) == 0U);
    assert(sourceOverStraightAlpha(0x00000000U, 0x80402010U) == 0x80402010U);
    assert(sourceOverStraightAlpha(0xFF112233U, 0x80402010U) == 0xFF112233U);
    assert(sourceOverStraightAlpha(0x80FF0000U, 0x800000FFU) == 0xC0AA0055U);
}

int main() {
    testPipeControlEncoding();
    testStateCommandLengths();
    testVertexAndShaderCommandLengths();
    testDrawAndBatchTermination();
    testBuiltinIsaShape();
    testRcsBatchTerminalMarkerHandling();
    testRcsCommandWhitelist();
    testBcsBatchValidation();
    testExtendedGen123dAndGpgpuBuilders();
    testTextureSampling();
    std::puts("[PASS] Gen12 command encoding, RCS validation, and texture sampling tests");
    return 0;
}
