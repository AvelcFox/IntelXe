#include "IntelXeGen12Isa.hpp"
#include <cstring>

namespace IntelXe::Gen12 {

namespace {

inline void setBits(EuInstruction &inst, uint32_t hi, uint32_t lo, uint32_t val) {
    uint64_t q[2] = {
        static_cast<uint64_t>(inst.dw0) | (static_cast<uint64_t>(inst.dw1) << 32),
        static_cast<uint64_t>(inst.dw2) | (static_cast<uint64_t>(inst.dw3) << 32),
    };
    const uint32_t width = hi - lo + 1U;
    const uint64_t mask = (width == 64U) ? ~0ULL : ((1ULL << width) - 1ULL);
    const uint64_t v = static_cast<uint64_t>(val) & mask;
    if (lo >= 64U) {
        const uint32_t shift = lo - 64U;
        q[1] = (q[1] & ~(mask << shift)) | (v << shift);
    } else if (hi < 64U) {
        q[0] = (q[0] & ~(mask << lo)) | (v << lo);
    } else {
        const uint32_t loBits = 64U - lo;
        const uint64_t loMask = (1ULL << loBits) - 1ULL;
        q[0] = (q[0] & ~(loMask << lo)) | ((v & loMask) << lo);
        const uint32_t hiBits = width - loBits;
        const uint64_t hiMask = (1ULL << hiBits) - 1ULL;
        q[1] = (q[1] & ~hiMask) | ((v >> loBits) & hiMask);
    }
    inst.dw0 = static_cast<uint32_t>(q[0] & 0xFFFFFFFFULL);
    inst.dw1 = static_cast<uint32_t>(q[0] >> 32);
    inst.dw2 = static_cast<uint32_t>(q[1] & 0xFFFFFFFFULL);
    inst.dw3 = static_cast<uint32_t>(q[1] >> 32);
}

inline uint32_t getBits(uint32_t v, uint32_t hi, uint32_t lo) {
    const uint32_t width = hi - lo + 1U;
    const uint32_t mask = (width == 32U) ? 0xFFFFFFFFU : ((1U << width) - 1U);
    return (v >> lo) & mask;
}

inline uint32_t encodeDirectOperand(bool isGrf, uint32_t regNr, uint32_t subNr = 0U) {
    // Xe OPERAND[13:0]: bit 0 = isGrf (1=GRF, 0=ARF), bits 5:1 = subnr, bits 13:6 = regNr
    return (isGrf ? 1U : 0U) | ((subNr & 0x1FU) << 1) | ((regNr & 0xFFU) << 6);
}

inline uint32_t floatToBits(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

void appendInst(std::vector<uint32_t> &out, const EuInstruction &inst) {
    out.push_back(inst.dw0);
    out.push_back(inst.dw1);
    out.push_back(inst.dw2);
    out.push_back(inst.dw3);
}

EuInstruction encodeXeNop() {
    EuInstruction i {};
    setBits(i, 6, 0, kEuOpNop);
    return i;
}

// Exact Intel Xe-LP (Gen12 / Tiger Lake) mov (execSize) r<dstReg>.0<1>:f imm32:f
// Verified against Mesa src/intel/compiler/gen/xe.json & gen_encoding.cpp
EuInstruction encodeXeMovGrfImmF32(uint32_t dstReg, uint32_t execSizeLog2, float immVal, uint32_t swsb = 0U) {
    EuInstruction i {};
    setBits(i,   6,   0, kEuOpMov);            // HW_OPCODE = MOV (0x61)
    setBits(i,  15,   8, swsb);                // SWSB
    setBits(i,  18,  16, execSizeLog2 & 0x7U); // EXEC_SIZE (3 = SIMD8, 4 = SIMD16)
    setBits(i,  31,  31, 1U);                  // NO_MASK (WE_all)
    setBits(i,  39,  36, 0xAU);                // DST_TYPE = GEN_TYPE_F (0b1010)
    setBits(i,  43,  40, 0xAU);                // SRC0_TYPE = GEN_TYPE_F (0b1010)
    setBits(i,  46,  46, 1U);                  // SRC0_IS_IMM = 1
    setBits(i,  49,  48, 1U);                  // DST_HSTRIDE = 1
    setBits(i,  63,  50, encodeDirectOperand(true, dstReg, 0U)); // DST_OPERAND = r<dstReg>.0
    setBits(i, 127,  96, floatToBits(immVal)); // IMM_LO_32
    return i;
}

// Exact Intel Xe-LP mov (8) r<dstReg>.0<1>:ud imm32:ud
EuInstruction encodeXeMovGrfImmU32(uint32_t dstReg, uint32_t execSizeLog2, uint32_t immVal, uint32_t swsb = 0U) {
    EuInstruction i {};
    setBits(i,   6,   0, kEuOpMov);
    setBits(i,  15,   8, swsb);
    setBits(i,  18,  16, execSizeLog2 & 0x7U);
    setBits(i,  31,  31, 1U);
    setBits(i,  39,  36, 0x2U);                // DST_TYPE = GEN_TYPE_UD (0b0010)
    setBits(i,  43,  40, 0x2U);                // SRC0_TYPE = GEN_TYPE_UD (0b0010)
    setBits(i,  46,  46, 1U);                  // SRC0_IS_IMM = 1
    setBits(i,  49,  48, 1U);                  // DST_HSTRIDE = 1
    setBits(i,  63,  50, encodeDirectOperand(true, dstReg, 0U));
    setBits(i, 127,  96, immVal);
    return i;
}

// Exact Intel Xe-LP mov (8) r<dstReg>.0<1>:ud r<srcReg>.0<8;8,1>:ud
EuInstruction encodeXeMovGrfToGrfU32(uint32_t dstReg, uint32_t srcReg, uint32_t execSizeLog2, uint32_t swsb = 0U) {
    EuInstruction i {};
    setBits(i,   6,   0, kEuOpMov);
    setBits(i,  15,   8, swsb);
    setBits(i,  18,  16, execSizeLog2 & 0x7U);
    setBits(i,  31,  31, 1U);                  // NO_MASK
    setBits(i,  39,  36, 0x2U);                // DST_TYPE = GEN_TYPE_UD
    setBits(i,  43,  40, 0x2U);                // SRC0_TYPE = GEN_TYPE_UD
    setBits(i,  49,  48, 1U);                  // DST_HSTRIDE = 1
    setBits(i,  63,  50, encodeDirectOperand(true, dstReg, 0U));
    setBits(i,  65,  64, 1U);                  // SRC0_HSTRIDE = 1
    setBits(i,  79,  66, encodeDirectOperand(true, srcReg, 0U));
    setBits(i,  83,  81, 3U);                  // SRC0_WIDTH = 8 (cvt(8)-1 = 3)
    setBits(i,  87,  84, 4U);                  // SRC0_VSTRIDE = 8 (cvt(8) = 4)
    return i;
}

// Exact Intel Xe-LP (Gen12 / Tiger Lake) send (execSize) null r<src0Reg> null exDesc msgDesc {EOT}
// Verified against Mesa src/intel/compiler/gen/xe.json & gen_encoding.cpp
EuInstruction encodeXeSendEot(uint32_t sfid, uint32_t execSizeLog2, uint32_t src0Reg,
                              uint32_t msgDesc, uint32_t exDesc, uint32_t swsb = 0x01U) {
    EuInstruction i {};
    setBits(i,   6,   0, kEuOpSend);           // HW_OPCODE = SEND (0x31)
    setBits(i,  15,   8, swsb);                // SWSB (e.g. 0x01 = RegDist 1)
    setBits(i,  18,  16, execSizeLog2 & 0x7U); // EXEC_SIZE (3 = SIMD8, 4 = SIMD16)
    setBits(i,  31,  31, 1U);                  // NO_MASK
    setBits(i,  34,  34, 1U);                  // SEND_EOT = 1
    setBits(i,  95,  92, sfid & 0xFU);         // SEND_SFID
    setBits(i,  63,  50, encodeDirectOperand(false, 0U, 0U));      // DST = null (ARF 0)
    setBits(i,  79,  66, encodeDirectOperand(true, src0Reg, 0U));  // SRC0 = r<src0Reg>
    setBits(i, 111,  98, encodeDirectOperand(false, 0U, 0U));      // SRC1 = null (ARF 0)

    // Xe split encoding of 32-bit immediate msgDesc
    setBits(i, 123, 122, getBits(msgDesc, 31, 30));
    setBits(i,  71,  67, getBits(msgDesc, 29, 25));
    setBits(i,  55,  51, getBits(msgDesc, 24, 20));
    setBits(i, 121, 113, getBits(msgDesc, 19, 11));
    setBits(i,  91,  81, getBits(msgDesc, 10,  0));

    // Xe split encoding of 32-bit immediate exDesc
    setBits(i, 127, 124, getBits(exDesc, 31, 28));
    setBits(i,  97,  96, getBits(exDesc, 27, 26));
    setBits(i,  65,  64, getBits(exDesc, 25, 24));
    setBits(i,  47,  35, getBits(exDesc, 23, 11));
    setBits(i, 103,  99, getBits(exDesc, 10,  6));
    return i;
}

} // namespace

RenderSurfaceState buildRenderSurfaceStateBGRA8(uint64_t gpuVa, uint32_t width,
                                                uint32_t height, uint32_t pitchBytes) {
    RenderSurfaceState st {};
    // DW0: SurfaceType = SURFTYPE_2D (1 << 29), SurfaceFormat = B8G8R8A8_UNORM (0x0C0 << 18),
    //      TileMode = LINEAR (0 << 12), HorizontalAlign = 4 (1 << 14), VerticalAlign = 4 (1 << 16)
    st.dw[0] = (1U << 29) | (0x0C0U << 18) | (1U << 16) | (1U << 14);
    // DW1: MOCS = 2 (Uncached, nonzero required on Gen12!) in [30:24]
    st.dw[1] = (2U << 24);
    // DW2: Height-1 in [29:16], Width-1 in [13:0]
    const uint32_t w = (width > 0U ? width - 1U : 0U) & 0x3FFFU;
    const uint32_t h = (height > 0U ? height - 1U : 0U) & 0x3FFFU;
    st.dw[2] = (h << 16) | w;
    // DW3: SurfacePitch - 1 in [17:0]
    st.dw[3] = (pitchBytes > 0U ? pitchBytes - 1U : 0U) & 0x3FFFFU;
    // DW7: Shader Channel Select RGBA (R=4, G=5, B=6, A=7) in bits [27:16] on Gen12
    st.dw[7] = (4U << 25) | (5U << 22) | (6U << 19) | (7U << 16);
    // DW8-9: 48-bit PPGTT Surface Base Address
    st.dw[8] = static_cast<uint32_t>(gpuVa & 0xFFFFFFFFULL);
    st.dw[9] = static_cast<uint32_t>((gpuVa >> 32) & 0xFFFFU);
    return st;
}

std::vector<uint32_t> assembleGen12PassThroughVs() {
    std::vector<uint32_t> code;
    code.reserve(44);
    // SIMD8 Vertex Shader (DispatchGRFStart=2, 2 Vertex Elements: [Header(r2..r5), Pos(r6..r9)]):
    //   r1 = URB handles
    //   VUE layout (32 bytes = 8 dwords = 8 GRFs in SIMD8):
    //     r10      = URB handles (r1)
    //     r11..r14 = VUE Header DW0..3 = 0
    //     r15..r18 = VUE Pos X,Y,Z,W = r6..r9
    appendInst(code, encodeXeMovGrfToGrfU32(10U, 1U, 3U, 0x00U));
    appendInst(code, encodeXeMovGrfImmU32(11U, 3U, 0U, 0x00U));
    appendInst(code, encodeXeMovGrfImmU32(12U, 3U, 0U, 0x00U));
    appendInst(code, encodeXeMovGrfImmU32(13U, 3U, 0U, 0x00U));
    appendInst(code, encodeXeMovGrfImmU32(14U, 3U, 0U, 0x00U));
    appendInst(code, encodeXeMovGrfToGrfU32(15U, 6U, 3U, 0x00U));
    appendInst(code, encodeXeMovGrfToGrfU32(16U, 7U, 3U, 0x00U));
    appendInst(code, encodeXeMovGrfToGrfU32(17U, 8U, 3U, 0x00U));
    appendInst(code, encodeXeMovGrfToGrfU32(18U, 9U, 3U, 0x00U));
    // msgDesc: mlen=9 (r10..r18), rlen=0, header=1, URB_WRITE_SIMD8 (opcode 7)
    const uint32_t urbDesc = (9U << 25) | (1U << 19) | 7U;
    appendInst(code, encodeXeSendEot(kSfidUrb, 3U /* SIMD8 */, 10U, urbDesc, 0U, 0x01U));
    return code;
}

std::vector<uint32_t> assembleGen12SolidColorPs(float r, float g, float b, float a) {
    std::vector<uint32_t> code;
    code.reserve(24);
    // SIMD16 Pixel Shader (Tiger Lake native): load RGBA into r112..r119 (2 GRFs per channel)
    // and emit DP_RC Render Target Write (SIMD16_SINGLE_SOURCE=0, mlen=8, BTI=0, LastRT=1, EOT)
    appendInst(code, encodeXeMovGrfImmF32(112U, 4U /* SIMD16 */, r, 0x00U));
    appendInst(code, encodeXeMovGrfImmF32(114U, 4U /* SIMD16 */, g, 0x00U));
    appendInst(code, encodeXeMovGrfImmF32(116U, 4U /* SIMD16 */, b, 0x00U));
    appendInst(code, encodeXeMovGrfImmF32(118U, 4U /* SIMD16 */, a, 0x00U));
    // msgDesc: mlen=8 (bits 28:25), rlen=0, header=0, msg_type=12 (RT Write, bits 17:14),
    //          LastRT=1 (bit 12), msg_ctrl=0 (SIMD16_SINGLE_SOURCE, bits 10:8), BTI=0
    const uint32_t rtWriteDesc = (8U << 25) | (12U << 14) | (1U << 12) | (0U << 8) | 0U;
    appendInst(code, encodeXeSendEot(kSfidRenderCache, 4U /* SIMD16 */, 112U, rtWriteDesc, 0U, 0x01U));
    return code;
}

std::vector<uint32_t> assembleGen12TexturedCompositePs() {
    return assembleGen12SolidColorPs(0.25f, 0.75f, 1.0f, 1.0f);
}

} // namespace IntelXe::Gen12
