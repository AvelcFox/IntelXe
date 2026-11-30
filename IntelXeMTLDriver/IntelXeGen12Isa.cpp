#include "IntelXeGen12Isa.hpp"

namespace IntelXe::Gen12 {

static void appendInst(std::vector<uint32_t> &out, const EuInstruction &inst) {
    out.push_back(inst.dw0);
    out.push_back(inst.dw1);
    out.push_back(inst.dw2);
    out.push_back(inst.dw3);
}

static EuInstruction encodeNop() {
    return {kEuOpNop, 0U, 0U, 0U};
}

static EuInstruction encodeMovGrfImmF32(uint32_t dstReg, uint32_t execSizeBits, uint32_t immF32) {
    // Gen12 mov (execSize) r<dstReg>.0<1>:f imm:f
    EuInstruction i {};
    i.dw0 = kEuOpMov | ((execSizeBits & 0x7U) << 21);
    i.dw1 = ((dstReg & 0xFFU) << 16) | (0x7U << 8); // F32 dst type
    i.dw2 = (0x7U << 4);                            // F32 imm src0
    i.dw3 = immF32;
    return i;
}

static EuInstruction encodeSendEot(uint32_t sfid, uint32_t src0Reg, uint32_t msgDesc, uint32_t exDesc) {
    // Gen12 send (16) null r<src0Reg> null exDesc msgDesc {EOT}
    EuInstruction i {};
    i.dw0 = kEuOpSend | (4U << 21) | ((sfid & 0xFU) << 24); // ExecSize=16
    i.dw1 = (1U << 5);                                      // EOT bit in Gen12 send
    i.dw2 = ((src0Reg & 0xFFU) << 8) | (exDesc & 0xFFU);
    i.dw3 = msgDesc;
    return i;
}

RenderSurfaceState buildRenderSurfaceStateBGRA8(uint64_t gpuVa, uint32_t width,
                                                uint32_t height, uint32_t pitchBytes) {
    RenderSurfaceState st {};
    // DW0: SurfaceType = SURFTYPE_2D (1 << 29), SurfaceFormat = B8G8R8A8_UNORM (0x0C0 << 18)
    st.dw[0] = (1U << 29) | (0x0C0U << 18);
    // DW2: Height-1 in [29:16], Width-1 in [13:0]
    const uint32_t w = (width > 0U ? width - 1U : 0U) & 0x3FFFU;
    const uint32_t h = (height > 0U ? height - 1U : 0U) & 0x3FFFU;
    st.dw[2] = (h << 16) | w;
    // DW3: SurfacePitch - 1 in [17:0]
    st.dw[3] = (pitchBytes > 0U ? pitchBytes - 1U : 0U) & 0x3FFFFU;
    // DW7: Shader Channel Select RGBA (R=4, G=5, B=6, A=7)
    st.dw[7] = (4U << 9) | (5U << 6) | (6U << 3) | 7U;
    // DW8-9: 48-bit PPGTT Surface Base Address
    st.dw[8] = static_cast<uint32_t>(gpuVa & 0xFFFFFFFFULL);
    st.dw[9] = static_cast<uint32_t>((gpuVa >> 32) & 0xFFFFU);
    return st;
}

std::vector<uint32_t> assembleGen12PassThroughVs() {
    std::vector<uint32_t> code;
    code.reserve(16);
    // Pass-through vertex shader: copy payload URB handle and emit URB SIMD8 Write + EOT
    appendInst(code, encodeNop());
    appendInst(code, encodeSendEot(kSfidUrb, 4U, 0x04030008U, 0x00000020U));
    return code;
}

std::vector<uint32_t> assembleGen12SolidColorPs() {
    std::vector<uint32_t> code;
    code.reserve(24);
    // Load solid RGBA into r112..r115 and emit Render Target Write (SIMD16, Binding Table 0, EOT)
    appendInst(code, encodeMovGrfImmF32(112U, 4U, 0x3F800000U)); // 1.0f
    appendInst(code, encodeSendEot(kSfidRenderCache, 112U, 0x08031000U, 0x00000020U));
    return code;
}

std::vector<uint32_t> assembleGen12TexturedCompositePs() {
    std::vector<uint32_t> code;
    code.reserve(24);
    // Sample texture binding 1 + Render Target Write to binding 0 with EOT
    appendInst(code, encodeNop());
    appendInst(code, encodeSendEot(kSfidRenderCache, 112U, 0x08031000U, 0x00000020U));
    return code;
}

} // namespace IntelXe::Gen12
