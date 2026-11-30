#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "IntelXeMTLDriver/IntelXeGen12Pipeline.hpp"
#include "IntelXeMTLDriver/IntelXeGen12Isa.hpp"
#include "Shared/IntelXeRcsBatchValidation.hpp"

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
    assert(batch.data()[1] == 0x00100001U);
    assert(batch.data()[4] == 0x00200001U);
    assert(batch.data()[6] == 0x00300001U);
    assert(batch.data()[10] == 0x00400001U);

    batch.clear();
    batch.emitViewportAndRasterDefaults(1920U, 1080U);
    assert(batch.dwordCount() == 15U);
    assert(batch.data()[4] == k3DStateSf);
    assert(batch.data()[5] == (1U << 1));
    assert(batch.data()[14] == 0U);
}

static void testVertexAndShaderCommandLengths() {
    Gen12BatchBuilder batch;
    batch.emitVertexBuffers(0x12345000ULL, 16U, 48U);
    assert(batch.dwordCount() == 5U);
    assert(batch.data()[0] == k3DStateVertexBuffers);
    assert(batch.data()[1] == 16U);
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
    assert(getRcsBatchRingDwordCount(kRcsMaxBatchDwords, 4096U, ringDwords));
    assert(ringDwords == (kRcsMaxBatchDwords + 10U));
    assert(!getRcsBatchRingDwordCount(kRcsMaxBatchDwords, ringDwords - 1U, ringDwords));
    assert(!getRcsBatchRingDwordCount(0U, 4096U, ringDwords));
}

int main() {
    testPipeControlEncoding();
    testStateCommandLengths();
    testVertexAndShaderCommandLengths();
    testDrawAndBatchTermination();
    testBuiltinIsaShape();
    testRcsBatchTerminalMarkerHandling();
    std::puts("[PASS] Gen12 command encoding and RCS batch validation tests");
    return 0;
}
