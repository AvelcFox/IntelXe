#include "IntelXeGen12Isa.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>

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

// Gen12 operand data type encodings (bits 39:36 / 43:40 / 47:44)
constexpr uint32_t kGenTypeUD = 0x2U;
constexpr uint32_t kGenTypeD  = 0x3U;
constexpr uint32_t kGenTypeF  = 0xAU;

// Gen12 conditional modifiers (bits 35:32)
constexpr uint32_t kCondNone = 0U;
constexpr uint32_t kCondZ    = 1U; // EQ
constexpr uint32_t kCondNZ   = 2U; // NE
constexpr uint32_t kCondG    = 3U; // GT
constexpr uint32_t kCondGE   = 4U; // GE
constexpr uint32_t kCondL    = 5U; // LT
constexpr uint32_t kCondLE   = 6U; // LE

void appendInst(std::vector<uint32_t> &out, const EuInstruction &inst) {
    out.push_back(inst.dw0);
    out.push_back(inst.dw1);
    out.push_back(inst.dw2);
    out.push_back(inst.dw3);
}

EuInstruction encodeXeSyncNop(uint32_t swsb) {
    EuInstruction i {};
    setBits(i,  6,  0, kEuOpSync);
    setBits(i, 15,  8, swsb & 0xFFU);
    setBits(i, 18, 16, 0U); // SIMD1
    setBits(i, 31, 31, 1U); // NO_MASK
    // FC = 0 (sync.nop)
    return i;
}

EuInstruction encodeXeMovGrfImm(uint32_t dstReg, uint32_t execSizeLog2,
                                uint32_t genType, uint32_t immBits, uint32_t swsb = 0U) {
    EuInstruction i {};
    setBits(i,   6,   0, kEuOpMov);
    setBits(i,  15,   8, swsb & 0xFFU);
    setBits(i,  18,  16, execSizeLog2 & 0x7U);
    setBits(i,  31,  31, 1U);
    setBits(i,  39,  36, genType & 0xFU);
    setBits(i,  43,  40, genType & 0xFU);
    setBits(i,  46,  46, 1U); // SRC0_IS_IMM = 1
    setBits(i,  49,  48, 1U); // DST_HSTRIDE = 1
    setBits(i,  63,  50, encodeDirectOperand(true, dstReg, 0U));
    setBits(i, 127,  96, immBits);
    return i;
}

EuInstruction encodeXeMovGrfImmF32(uint32_t dstReg, uint32_t execSizeLog2, float immVal, uint32_t swsb = 0U) {
    return encodeXeMovGrfImm(dstReg, execSizeLog2, kGenTypeF, floatToBits(immVal), swsb);
}

EuInstruction encodeXeMovGrfImmU32(uint32_t dstReg, uint32_t execSizeLog2, uint32_t immVal, uint32_t swsb = 0U) {
    return encodeXeMovGrfImm(dstReg, execSizeLog2, kGenTypeUD, immVal, swsb);
}

EuInstruction encodeXeMovGrfToGrf(uint32_t dstReg, uint32_t srcReg, uint32_t execSizeLog2,
                                  uint32_t dstType, uint32_t srcType,
                                  bool srcNeg = false, bool srcAbs = false, uint32_t swsb = 0U) {
    EuInstruction i {};
    setBits(i,   6,   0, kEuOpMov);
    setBits(i,  15,   8, swsb & 0xFFU);
    setBits(i,  18,  16, execSizeLog2 & 0x7U);
    setBits(i,  31,  31, 1U);
    setBits(i,  39,  36, dstType & 0xFU);
    setBits(i,  43,  40, srcType & 0xFU);
    setBits(i,  49,  48, 1U);
    setBits(i,  63,  50, encodeDirectOperand(true, dstReg, 0U));
    setBits(i,  65,  64, 1U); // SRC0_HSTRIDE = 1
    setBits(i,  79,  66, encodeDirectOperand(true, srcReg, 0U));
    setBits(i,  83,  81, 3U); // SRC0_WIDTH = 8
    setBits(i,  87,  84, 4U); // SRC0_VSTRIDE = 8
    if (srcAbs) {
        setBits(i, 44, 44, 1U);
    }
    if (srcNeg) {
        setBits(i, 45, 45, 1U);
    }
    return i;
}

EuInstruction encodeXeMovGrfToGrfU32(uint32_t dstReg, uint32_t srcReg, uint32_t execSizeLog2, uint32_t swsb = 0U) {
    return encodeXeMovGrfToGrf(dstReg, srcReg, execSizeLog2, kGenTypeUD, kGenTypeUD, false, false, swsb);
}

// Binary ALU instruction (add, mul, sel, and, or, xor, shl, shr, asr, cmp, math)
EuInstruction encodeXeBinaryGrf(uint32_t opcode, uint32_t dstReg, uint32_t src0Reg, uint32_t src1Reg,
                                uint32_t execSizeLog2, uint32_t genType,
                                uint32_t condOrFc = 0U, bool src1Neg = false, uint32_t swsb = 0U,
                                bool predicated = false) {
    EuInstruction i {};
    setBits(i,   6,   0, opcode & 0x7FU);
    setBits(i,  15,   8, swsb & 0xFFU);
    setBits(i,  18,  16, execSizeLog2 & 0x7U);
    if (predicated) {
        setBits(i, 25, 22, 1U); // PredCtrl = normal (f0.0)
    }
    setBits(i,  31,  31, 1U); // NO_MASK
    setBits(i,  35,  32, condOrFc & 0xFU);
    setBits(i,  39,  36, genType & 0xFU);
    setBits(i,  43,  40, genType & 0xFU);
    setBits(i,  47,  44, genType & 0xFU);
    setBits(i,  49,  48, 1U); // DST_HSTRIDE = 1
    setBits(i,  63,  50, encodeDirectOperand(true, dstReg, 0U));

    // SRC0
    setBits(i,  65,  64, 1U); // SRC0_HSTRIDE = 1
    setBits(i,  79,  66, encodeDirectOperand(true, src0Reg, 0U));
    setBits(i,  83,  81, 3U); // SRC0_WIDTH = 8
    setBits(i,  87,  84, 4U); // SRC0_VSTRIDE = 8

    // SRC1
    if (src1Neg) {
        setBits(i, 93, 93, 1U); // SRC1_NEG
    }
    setBits(i,  97,  96, 1U); // SRC1_HSTRIDE = 1
    setBits(i, 111,  98, encodeDirectOperand(true, src1Reg, 0U));
    setBits(i, 115, 113, 3U); // SRC1_WIDTH = 8
    setBits(i, 119, 116, 4U); // SRC1_VSTRIDE = 8
    return i;
}

// Unary extended math instruction (rcp/inv, sqrt, rsq, sin, cos, exp, log)
EuInstruction encodeXeMathUnary(uint32_t mathFc, uint32_t dstReg, uint32_t src0Reg,
                                uint32_t execSizeLog2, uint32_t swsb = 0U) {
    EuInstruction i {};
    setBits(i,   6,   0, kEuOpMath);
    setBits(i,  15,   8, swsb & 0xFFU);
    setBits(i,  18,  16, execSizeLog2 & 0x7U);
    setBits(i,  31,  31, 1U);
    setBits(i,  35,  32, mathFc & 0xFU);
    setBits(i,  39,  36, kGenTypeF);
    setBits(i,  43,  40, kGenTypeF);
    setBits(i,  49,  48, 1U);
    setBits(i,  63,  50, encodeDirectOperand(true, dstReg, 0U));
    setBits(i,  65,  64, 1U);
    setBits(i,  79,  66, encodeDirectOperand(true, src0Reg, 0U));
    setBits(i,  83,  81, 3U);
    setBits(i,  87,  84, 4U);
    return i;
}

// Exact Intel Xe-LP (Gen12 / Tiger Lake) send instruction (supports EOT or non-EOT with dst GRF)
EuInstruction encodeXeSend(uint32_t sfid, uint32_t execSizeLog2,
                           bool dstIsGrf, uint32_t dstReg,
                           uint32_t src0Reg, bool src1IsGrf, uint32_t src1Reg,
                           uint32_t msgDesc, uint32_t exDesc,
                           bool eot, uint32_t swsb) {
    EuInstruction i {};
    setBits(i,   6,   0, kEuOpSend);
    setBits(i,  15,   8, swsb & 0xFFU);
    setBits(i,  18,  16, execSizeLog2 & 0x7U);
    setBits(i,  31,  31, 1U);
    setBits(i,  34,  34, eot ? 1U : 0U);
    setBits(i,  95,  92, sfid & 0xFU);
    setBits(i,  63,  50, encodeDirectOperand(dstIsGrf, dstIsGrf ? dstReg : 0U, 0U));
    setBits(i,  79,  66, encodeDirectOperand(true, src0Reg, 0U));
    setBits(i, 111,  98, encodeDirectOperand(src1IsGrf, src1IsGrf ? src1Reg : 0U, 0U));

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

EuInstruction encodeXeSendEot(uint32_t sfid, uint32_t execSizeLog2, uint32_t src0Reg,
                              uint32_t msgDesc, uint32_t exDesc, uint32_t swsb = 0x01U) {
    return encodeXeSend(sfid, execSizeLog2, false, 0U, src0Reg, false, 0U, msgDesc, exDesc, true, swsb);
}

// Track SWSB tokens and in-order register distance to avoid RAW/WAW hazards on Gen12 EU.
struct SwsbTracker {
    uint32_t nextSbid = 0U;
    // Map GRF register -> active out-of-order SBID (0..15) or -1 if in-order
    int32_t regSbid[128];
    // Map GRF register -> last in-order instruction index that wrote it (0 = none)
    uint32_t lastWriteSeq[128];
    uint32_t inOrderSeq = 1U;

    SwsbTracker() {
        for (int i = 0; i < 128; ++i) {
            regSbid[i] = -1;
            lastWriteSeq[i] = 0U;
        }
    }

    uint32_t allocSbid() {
        const uint32_t id = nextSbid & 0xFU;
        nextSbid = (nextSbid + 1U) & 0xFU;
        return id;
    }

    // Emits sync.nop for any out-of-order SBID on read registers and returns RegDist byte.
    uint32_t waitBeforeRead(std::vector<uint32_t> &code, uint32_t reg, uint32_t span) {
        uint32_t minDist = 0U;
        uint32_t waitedMask = 0U;
        for (uint32_t r = reg; r < reg + span && r < 128U; ++r) {
            if (regSbid[r] >= 0) {
                const uint32_t sbid = static_cast<uint32_t>(regSbid[r]);
                if ((waitedMask & (1U << sbid)) == 0U) {
                    appendInst(code, encodeXeSyncNop(0x20U | sbid)); // DstDep wait
                    waitedMask |= (1U << sbid);
                }
                regSbid[r] = -1;
            }
            if (lastWriteSeq[r] != 0U && inOrderSeq > lastWriteSeq[r]) {
                const uint32_t dist = inOrderSeq - lastWriteSeq[r];
                if (dist <= 7U && (minDist == 0U || dist < minDist)) {
                    minDist = dist;
                }
            }
        }
        return minDist;
    }

    void markInOrderWrite(uint32_t reg, uint32_t span) {
        for (uint32_t r = reg; r < reg + span && r < 128U; ++r) {
            regSbid[r] = -1;
            lastWriteSeq[r] = inOrderSeq;
        }
        ++inOrderSeq;
    }

    void markOutOfOrderWrite(uint32_t reg, uint32_t span, uint32_t sbid) {
        for (uint32_t r = reg; r < reg + span && r < 128U; ++r) {
            regSbid[r] = static_cast<int32_t>(sbid);
            lastWriteSeq[r] = 0U;
        }
    }
};

} // namespace

RenderSurfaceState buildRenderSurfaceState2D(uint64_t gpuVa, uint32_t width,
                                             uint32_t height, uint32_t pitchBytes,
                                             uint32_t surfaceFormat) {
    RenderSurfaceState st {};
    // DW0: SurfaceType = SURFTYPE_2D (1 << 29), Format in [26:18], Linear, HAlign=4, VAlign=4
    st.dw[0] = (1U << 29) | ((surfaceFormat & 0x1FFU) << 18) | (1U << 16) | (1U << 14);
    // DW1: MOCS = 1 (PTE-derived, programmed by kernel initializeRcsMocs) in [30:24]
    st.dw[1] = (1U << 24);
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

RenderSurfaceState buildRenderSurfaceStateBGRA8(uint64_t gpuVa, uint32_t width,
                                                uint32_t height, uint32_t pitchBytes) {
    return buildRenderSurfaceState2D(gpuVa, width, height, pitchBytes, kSurfFmtB8G8R8A8Unorm);
}

RenderSurfaceState buildBufferSurfaceState(uint64_t gpuVa, uint32_t byteSize) {
    RenderSurfaceState st {};
    const uint32_t elemCount = (byteSize > 0U) ? (byteSize - 1U) : 0U;
    // DW0: SurfaceType = SURFTYPE_BUFFER (4 << 29), SurfaceFormat = RAW (0x1FF << 18)
    st.dw[0] = (4U << 29) | (kSurfFmtRaw << 18);
    st.dw[1] = (1U << 24); // MOCS = 1
    // DW2: Width [6:0] = bits 6:0 of size-1, Height [29:16] = bits 20:7 of size-1
    st.dw[2] = (elemCount & 0x7FU) | (((elemCount >> 7U) & 0x3FFFU) << 16);
    // DW3: Depth [31:21] = bits 31:21 of size-1, Pitch = 0 (1 byte stride for RAW)
    st.dw[3] = ((elemCount >> 21U) & 0x7FFU) << 21;
    st.dw[7] = (4U << 25) | (5U << 22) | (6U << 19) | (7U << 16);
    st.dw[8] = static_cast<uint32_t>(gpuVa & 0xFFFFFFFFULL);
    st.dw[9] = static_cast<uint32_t>((gpuVa >> 32) & 0xFFFFU);
    return st;
}

SamplerState buildSamplerState(SamplerFilter minFilter, SamplerFilter magFilter,
                               SamplerAddressMode addrU, SamplerAddressMode addrV) {
    SamplerState s {};
    const uint32_t minF = (minFilter == SamplerFilter::Linear) ? 1U : 0U;
    const uint32_t magF = (magFilter == SamplerFilter::Linear) ? 1U : 0U;
    // DW0: MinModeFilter [16:14], MagModeFilter [19:17], MipModeFilter=NONE (0)
    s.dw[0] = (magF << 17) | (minF << 14);
    // DW1: MaxLOD=0, MinLOD=0
    s.dw[1] = 0U;
    // DW2: Default border color pointer = 0
    s.dw[2] = 0U;
    // DW3: TCX [8:6], TCY [5:3], TCZ [2:0] address control modes
    const uint32_t u = static_cast<uint32_t>(addrU) & 0x7U;
    const uint32_t v = static_cast<uint32_t>(addrV) & 0x7U;
    s.dw[3] = (u << 6) | (v << 3) | (static_cast<uint32_t>(SamplerAddressMode::Clamp) & 0x7U);
    return s;
}

std::vector<uint32_t> assembleGen12PassThroughVs() {
    std::vector<uint32_t> code;
    code.reserve(44);
    appendInst(code, encodeXeMovGrfToGrfU32(10U, 1U, 3U, 0x00U));
    appendInst(code, encodeXeMovGrfImmU32(11U, 3U, 0U, 0x00U));
    appendInst(code, encodeXeMovGrfImmU32(12U, 3U, 0U, 0x00U));
    appendInst(code, encodeXeMovGrfImmU32(13U, 3U, 0U, 0x00U));
    appendInst(code, encodeXeMovGrfImmU32(14U, 3U, 0U, 0x00U));
    appendInst(code, encodeXeMovGrfToGrfU32(15U, 2U, 3U, 0x00U));
    appendInst(code, encodeXeMovGrfToGrfU32(16U, 3U, 3U, 0x00U));
    appendInst(code, encodeXeMovGrfToGrfU32(17U, 4U, 3U, 0x00U));
    appendInst(code, encodeXeMovGrfToGrfU32(18U, 5U, 3U, 0x00U));
    const uint32_t urbDesc = (9U << 25) | (1U << 19) | 7U;
    appendInst(code, encodeXeSendEot(kSfidUrb, 3U /* SIMD8 */, 10U, urbDesc, 0U, 0x01U));
    return code;
}

std::vector<uint32_t> assembleGen12SolidColorPs(float r, float g, float b, float a) {
    std::vector<uint32_t> code;
    code.reserve(24);
    appendInst(code, encodeXeMovGrfImmF32(112U, 4U /* SIMD16 */, r, 0x00U));
    appendInst(code, encodeXeMovGrfImmF32(114U, 4U /* SIMD16 */, g, 0x00U));
    appendInst(code, encodeXeMovGrfImmF32(116U, 4U /* SIMD16 */, b, 0x00U));
    appendInst(code, encodeXeMovGrfImmF32(118U, 4U /* SIMD16 */, a, 0x00U));
    const uint32_t rtWriteDesc = (8U << 25) | (12U << 14) | (1U << 12) | (0U << 8) | 0U;
    appendInst(code, encodeXeSendEot(kSfidRenderCache, 4U /* SIMD16 */, 112U, rtWriteDesc, 0U, 0x01U));
    return code;
}

std::vector<uint32_t> assembleGen12TexturedCompositePs() {
    // SIMD16 textured PS: sample BTI=4 / Sampler=0 using interpolated UV (r6..r9) into r112..r119,
    // wait on SBID 0 via sync.nop, and write RGBA to RT0 (BTI=0) with EOT.
    std::vector<uint32_t> code;
    code.reserve(32);
    // Copy UV payload (r6..r7 = U, r8..r9 = V) into message payload r104..r107
    appendInst(code, encodeXeMovGrfToGrf(104U, 6U, 4U, kGenTypeF, kGenTypeF, false, false, 0x00U));
    appendInst(code, encodeXeMovGrfToGrf(106U, 8U, 4U, kGenTypeF, kGenTypeF, false, false, 0x00U));
    // Sampler message: SIMD16 sample (msg_type=0, simd_mode=2 (SIMD16) in [18:17], mlen=4, rlen=8,
    //                  header=0, sampler=0 [11:8], BTI=4 [7:0]), SetSBID=0 (0x40)
    const uint32_t sampleDesc = (4U << 25) | (8U << 20) | (2U << 17) | (0U << 12) | (0U << 8) | 4U;
    appendInst(code, encodeXeSend(kSfidSampler, 4U, true, 112U, 104U, false, 0U,
                                  sampleDesc, 0U, false, 0x41U));
    // Wait for sampler SBID 0 write completion before DP_RC RT write
    appendInst(code, encodeXeSyncNop(0x20U));
    const uint32_t rtWriteDesc = (8U << 25) | (12U << 14) | (1U << 12) | (0U << 8) | 0U;
    appendInst(code, encodeXeSendEot(kSfidRenderCache, 4U, 112U, rtWriteDesc, 0U, 0x00U));
    return code;
}

IsaLoweringResult compileIrToGen12Isa(const IrFunction &fn) {
    IsaLoweringResult res {};
    if (!fn.valid && fn.instructions.empty()) {
        res.error = fn.error.empty() ? "Empty or invalid IR function" : fn.error;
        return res;
    }

    const bool isSimd16 = (fn.stage == ShaderStage::Fragment);
    const uint32_t execLog2 = isSimd16 ? 4U : 3U; // 4 = SIMD16, 3 = SIMD8
    const uint32_t regSpan = isSimd16 ? 2U : 1U;  // GRFs per virtual scalar register
    res.dispatchWidth = isSimd16 ? 16U : 8U;

    // Physical GRF map:
    //   r0..r15  : hardware thread payload (URB handles, vertex inputs, barycentrics/varyings, thread IDs)
    //   r16..r99 : general-purpose virtual register allocation pool
    //   r100..r127: message send/receive scratch (URB, Sampler, Dataport, Render Target Write)
    constexpr uint32_t kFirstAllocGrf = 16U;
    constexpr uint32_t kLastAllocGrf  = 98U;
    uint32_t nextGrf = kFirstAllocGrf;
    std::unordered_map<uint32_t, uint32_t> vregToGrf;

    auto allocGrfFor = [&](uint32_t vreg) -> uint32_t {
        if (vreg == 0U) {
            return 0U;
        }
        auto it = vregToGrf.find(vreg);
        if (it != vregToGrf.end()) {
            return it->second;
        }
        if (nextGrf + regSpan > kLastAllocGrf) {
            // Simple ring reuse fallback when register pressure exceeds 40 SIMD16 / 82 SIMD8 regs
            nextGrf = kFirstAllocGrf;
        }
        const uint32_t g = nextGrf;
        nextGrf += regSpan;
        vregToGrf[vreg] = g;
        return g;
    };

    auto lookupGrf = [&](uint32_t vreg) -> uint32_t {
        auto it = vregToGrf.find(vreg);
        if (it != vregToGrf.end()) {
            return it->second;
        }
        return allocGrfFor(vreg);
    };

    SwsbTracker swsb;
    auto &code = res.instructions;
    code.reserve(fn.instructions.size() * 8U + 32U);

    bool emittedEot = false;
    uint32_t maxUsedGrf = 16U;
    uint32_t maxBti = 0U;
    uint32_t maxSampler = 0U;

    // Pending VS outputs (Position + up to 4 varyings)
    uint32_t vsPosRegs[4] = {0U, 0U, 0U, 0U};
    bool hasVsPos = false;
    uint32_t vsVarRegs[4][4] {};
    uint32_t vsVarCount = 0U;

    auto genTypeFor = [](IrType t) -> uint32_t {
        switch (t) {
            case IrType::Int32:  return kGenTypeD;
            case IrType::Uint32:
            case IrType::Bool:   return kGenTypeUD;
            case IrType::Float32:
            default:             return kGenTypeF;
        }
    };

    for (const auto &inst : fn.instructions) {
        switch (inst.op) {
            case IrOp::Nop:
                break;

            case IrOp::ConstF32:
            case IrOp::ConstI32:
            case IrOp::ConstU32: {
                const uint32_t dst = allocGrfFor(inst.dst);
                const uint32_t ty = (inst.op == IrOp::ConstF32) ? kGenTypeF
                                  : (inst.op == IrOp::ConstI32) ? kGenTypeD : kGenTypeUD;
                appendInst(code, encodeXeMovGrfImm(dst, execLog2, ty, inst.imm0, 0x00U));
                swsb.markInOrderWrite(dst, regSpan);
                maxUsedGrf = std::max(maxUsedGrf, dst + regSpan);
                break;
            }

            case IrOp::Mov:
            case IrOp::FNeg:
            case IrOp::FAbs:
            case IrOp::IToF:
            case IrOp::UToF:
            case IrOp::FToI:
            case IrOp::FToU: {
                const uint32_t s0 = lookupGrf(inst.src[0]);
                const uint32_t dst = allocGrfFor(inst.dst);
                const uint32_t dep = swsb.waitBeforeRead(code, s0, regSpan);
                uint32_t dstTy = genTypeFor(inst.type);
                uint32_t srcTy = dstTy;
                if (inst.op == IrOp::IToF) { dstTy = kGenTypeF; srcTy = kGenTypeD; }
                else if (inst.op == IrOp::UToF) { dstTy = kGenTypeF; srcTy = kGenTypeUD; }
                else if (inst.op == IrOp::FToI) { dstTy = kGenTypeD; srcTy = kGenTypeF; }
                else if (inst.op == IrOp::FToU) { dstTy = kGenTypeUD; srcTy = kGenTypeF; }
                appendInst(code, encodeXeMovGrfToGrf(dst, s0, execLog2, dstTy, srcTy,
                                                     inst.op == IrOp::FNeg,
                                                     inst.op == IrOp::FAbs, dep));
                swsb.markInOrderWrite(dst, regSpan);
                maxUsedGrf = std::max(maxUsedGrf, dst + regSpan);
                break;
            }

            case IrOp::FAdd:
            case IrOp::FSub:
            case IrOp::FMul:
            case IrOp::FMin:
            case IrOp::FMax:
            case IrOp::IAdd:
            case IrOp::ISub:
            case IrOp::IMul:
            case IrOp::BitAnd:
            case IrOp::BitOr:
            case IrOp::BitXor:
            case IrOp::Shl:
            case IrOp::ShrU:
            case IrOp::ShrS: {
                const uint32_t s0 = lookupGrf(inst.src[0]);
                const uint32_t s1 = lookupGrf(inst.src[1]);
                const uint32_t dst = allocGrfFor(inst.dst);
                const uint32_t d0 = swsb.waitBeforeRead(code, s0, regSpan);
                const uint32_t d1 = swsb.waitBeforeRead(code, s1, regSpan);
                const uint32_t dep = (d0 != 0U && d1 != 0U) ? std::min(d0, d1) : (d0 | d1);

                uint32_t op = kEuOpAdd;
                uint32_t cond = kCondNone;
                bool negS1 = false;
                uint32_t ty = genTypeFor(inst.type);
                switch (inst.op) {
                    case IrOp::FAdd:   op = kEuOpAdd; ty = kGenTypeF; break;
                    case IrOp::FSub:   op = kEuOpAdd; ty = kGenTypeF; negS1 = true; break;
                    case IrOp::FMul:   op = kEuOpMul; ty = kGenTypeF; break;
                    case IrOp::FMin:   op = kEuOpSel; ty = kGenTypeF; cond = kCondL; break;
                    case IrOp::FMax:   op = kEuOpSel; ty = kGenTypeF; cond = kCondG; break;
                    case IrOp::IAdd:   op = kEuOpAdd; break;
                    case IrOp::ISub:   op = kEuOpAdd; negS1 = true; break;
                    case IrOp::IMul:   op = kEuOpMul; break;
                    case IrOp::BitAnd: op = kEuOpAnd; ty = kGenTypeUD; break;
                    case IrOp::BitOr:  op = kEuOpOr;  ty = kGenTypeUD; break;
                    case IrOp::BitXor: op = kEuOpXor; ty = kGenTypeUD; break;
                    case IrOp::Shl:    op = kEuOpShl; ty = kGenTypeUD; break;
                    case IrOp::ShrU:   op = kEuOpShr; ty = kGenTypeUD; break;
                    case IrOp::ShrS:   op = kEuOpAsr; ty = kGenTypeD;  break;
                    default: break;
                }
                appendInst(code, encodeXeBinaryGrf(op, dst, s0, s1, execLog2, ty, cond, negS1, dep));
                swsb.markInOrderWrite(dst, regSpan);
                maxUsedGrf = std::max(maxUsedGrf, dst + regSpan);
                break;
            }

            case IrOp::FDiv:
            case IrOp::FPow: {
                const uint32_t s0 = lookupGrf(inst.src[0]);
                const uint32_t s1 = lookupGrf(inst.src[1]);
                const uint32_t dst = allocGrfFor(inst.dst);
                const uint32_t d0 = swsb.waitBeforeRead(code, s0, regSpan);
                const uint32_t d1 = swsb.waitBeforeRead(code, s1, regSpan);
                const uint32_t dep = (d0 != 0U && d1 != 0U) ? std::min(d0, d1) : (d0 | d1);
                const uint32_t fc = (inst.op == IrOp::FDiv) ? kMathFcFdiv : kMathFcPow;
                appendInst(code, encodeXeBinaryGrf(kEuOpMath, dst, s0, s1, execLog2, kGenTypeF, fc, false, dep));
                swsb.markInOrderWrite(dst, regSpan);
                maxUsedGrf = std::max(maxUsedGrf, dst + regSpan);
                break;
            }

            case IrOp::FRcp:
            case IrOp::FSqrt:
            case IrOp::FRsq:
            case IrOp::FSin:
            case IrOp::FCos:
            case IrOp::FExp2:
            case IrOp::FLog2: {
                const uint32_t s0 = lookupGrf(inst.src[0]);
                const uint32_t dst = allocGrfFor(inst.dst);
                const uint32_t dep = swsb.waitBeforeRead(code, s0, regSpan);
                uint32_t fc = kMathFcInv;
                switch (inst.op) {
                    case IrOp::FRcp:  fc = kMathFcInv;  break;
                    case IrOp::FSqrt: fc = kMathFcSqrt; break;
                    case IrOp::FRsq:  fc = kMathFcRsq;  break;
                    case IrOp::FSin:  fc = kMathFcSin;  break;
                    case IrOp::FCos:  fc = kMathFcCos;  break;
                    case IrOp::FExp2: fc = kMathFcExp;  break;
                    case IrOp::FLog2: fc = kMathFcLog;  break;
                    default: break;
                }
                appendInst(code, encodeXeMathUnary(fc, dst, s0, execLog2, dep));
                swsb.markInOrderWrite(dst, regSpan);
                maxUsedGrf = std::max(maxUsedGrf, dst + regSpan);
                break;
            }

            case IrOp::CmpLt:
            case IrOp::CmpLe:
            case IrOp::CmpGt:
            case IrOp::CmpGe:
            case IrOp::CmpEq:
            case IrOp::CmpNe: {
                const uint32_t s0 = lookupGrf(inst.src[0]);
                const uint32_t s1 = lookupGrf(inst.src[1]);
                const uint32_t dst = allocGrfFor(inst.dst);
                const uint32_t d0 = swsb.waitBeforeRead(code, s0, regSpan);
                const uint32_t d1 = swsb.waitBeforeRead(code, s1, regSpan);
                const uint32_t dep = (d0 != 0U && d1 != 0U) ? std::min(d0, d1) : (d0 | d1);
                uint32_t cond = kCondZ;
                switch (inst.op) {
                    case IrOp::CmpLt: cond = kCondL;  break;
                    case IrOp::CmpLe: cond = kCondLE; break;
                    case IrOp::CmpGt: cond = kCondG;  break;
                    case IrOp::CmpGe: cond = kCondGE; break;
                    case IrOp::CmpEq: cond = kCondZ;  break;
                    case IrOp::CmpNe: cond = kCondNZ; break;
                    default: break;
                }
                appendInst(code, encodeXeBinaryGrf(kEuOpCmp, dst, s0, s1, execLog2,
                                                   genTypeFor(inst.type), cond, false, dep));
                swsb.markInOrderWrite(dst, regSpan);
                maxUsedGrf = std::max(maxUsedGrf, dst + regSpan);
                break;
            }

            case IrOp::Select: {
                const uint32_t condReg = lookupGrf(inst.src[0]);
                const uint32_t tReg = lookupGrf(inst.src[1]);
                const uint32_t fReg = lookupGrf(inst.src[2]);
                const uint32_t dst = allocGrfFor(inst.dst);
                const uint32_t dc = swsb.waitBeforeRead(code, condReg, regSpan);
                // Set flag register f0.0 from condReg != 0
                appendInst(code, encodeXeBinaryGrf(kEuOpCmp, 100U, condReg, condReg, execLog2,
                                                   kGenTypeUD, kCondNZ, false, dc));
                swsb.markInOrderWrite(100U, regSpan);
                const uint32_t dt = swsb.waitBeforeRead(code, tReg, regSpan);
                const uint32_t df = swsb.waitBeforeRead(code, fReg, regSpan);
                const uint32_t dep = (dt != 0U && df != 0U) ? std::min(dt, df) : (dt | df);
                appendInst(code, encodeXeBinaryGrf(kEuOpSel, dst, tReg, fReg, execLog2,
                                                   genTypeFor(inst.type), kCondNone, false,
                                                   dep ? dep : 1U, true));
                swsb.markInOrderWrite(dst, regSpan);
                maxUsedGrf = std::max(maxUsedGrf, dst + regSpan);
                break;
            }

            case IrOp::LoadVertexInput: {
                // VS payload convention: DispatchGRFStart=2 -> attr A comp C lives at r(2 + A*4 + C)
                const uint32_t srcGrf = 2U + (inst.imm0 & 0x3U) * 4U + (inst.imm1 & 0x3U);
                const uint32_t dst = allocGrfFor(inst.dst);
                appendInst(code, encodeXeMovGrfToGrf(dst, srcGrf, execLog2, kGenTypeF, kGenTypeF, false, false, 0x00U));
                swsb.markInOrderWrite(dst, regSpan);
                maxUsedGrf = std::max(maxUsedGrf, dst + regSpan);
                break;
            }

            case IrOp::LoadStageIn: {
                // PS payload convention: interpolated varyings start at r6 (2 GRFs per component in SIMD16)
                const uint32_t srcGrf = 6U + ((inst.imm0 & 0x3U) * 4U + (inst.imm1 & 0x3U)) * regSpan;
                const uint32_t dst = allocGrfFor(inst.dst);
                appendInst(code, encodeXeMovGrfToGrf(dst, srcGrf < 100U ? srcGrf : 6U, execLog2,
                                                     kGenTypeF, kGenTypeF, false, false, 0x00U));
                swsb.markInOrderWrite(dst, regSpan);
                maxUsedGrf = std::max(maxUsedGrf, dst + regSpan);
                break;
            }

            case IrOp::LoadThreadId: {
                // GPGPU payload convention: r1.0..r1.2 hold group IDs; r2 holds local invocation lane IDs
                const uint32_t srcGrf = (inst.imm0 == 0U) ? 2U : (inst.imm0 == 1U ? 3U : 4U);
                const uint32_t dst = allocGrfFor(inst.dst);
                appendInst(code, encodeXeMovGrfToGrfU32(dst, srcGrf, execLog2, 0x00U));
                swsb.markInOrderWrite(dst, regSpan);
                maxUsedGrf = std::max(maxUsedGrf, dst + regSpan);
                break;
            }

            case IrOp::LoadUniform: {
                // Load uniform dword from BTI (16 + bufIndex for 3D, bufIndex for Compute) via DC1 untyped read
                const uint32_t bti = (fn.stage == ShaderStage::Compute)
                                   ? (inst.imm0 & 0xFU)
                                   : (16U + (inst.imm0 & 0xFU));
                maxBti = std::max(maxBti, bti);
                const uint32_t dst = allocGrfFor(inst.dst);
                const uint32_t addrGrf = 102U;
                appendInst(code, encodeXeMovGrfImmU32(addrGrf, execLog2, inst.imm1 * 4U, 0x00U));
                swsb.markInOrderWrite(addrGrf, regSpan);
                const uint32_t sbid = swsb.allocSbid();
                // DC1 untyped surface read: msg_type=1 (bits 17:14), cmask=0xE (R only, bits 11:8),
                // simdMode = isSimd16 ? 1 (SIMD16) : 2 (SIMD8) in [13:12], mlen=regSpan, rlen=regSpan
                const uint32_t simdField = isSimd16 ? 1U : 2U;
                const uint32_t msgDesc = (regSpan << 25) | (regSpan << 20) | (1U << 14) |
                                         (simdField << 12) | (0xEU << 8) | (bti & 0xFFU);
                appendInst(code, encodeXeSend(kSfidDataCache1, execLog2, true, dst, addrGrf,
                                              false, 0U, msgDesc, 0U, false, 0x40U | sbid));
                swsb.markOutOfOrderWrite(dst, regSpan, sbid);
                maxUsedGrf = std::max(maxUsedGrf, dst + regSpan);
                break;
            }

            case IrOp::LoadBuffer: {
                const uint32_t bti = (fn.stage == ShaderStage::Compute)
                                   ? (inst.imm0 & 0xFU)
                                   : (16U + (inst.imm0 & 0xFU));
                maxBti = std::max(maxBti, bti);
                const uint32_t idxGrf = lookupGrf(inst.src[0]);
                const uint32_t dst = allocGrfFor(inst.dst);
                const uint32_t dep = swsb.waitBeforeRead(code, idxGrf, regSpan);
                // Byte offset = elementIndex << 2
                appendInst(code, encodeXeMovGrfImmU32(101U, execLog2, 2U, 0x00U));
                swsb.markInOrderWrite(101U, regSpan);
                appendInst(code, encodeXeBinaryGrf(kEuOpShl, 102U, idxGrf, 101U, execLog2,
                                                   kGenTypeUD, kCondNone, false, dep ? dep : 1U));
                swsb.markInOrderWrite(102U, regSpan);
                const uint32_t sbid = swsb.allocSbid();
                const uint32_t simdField = isSimd16 ? 1U : 2U;
                const uint32_t msgDesc = (regSpan << 25) | (regSpan << 20) | (1U << 14) |
                                         (simdField << 12) | (0xEU << 8) | (bti & 0xFFU);
                appendInst(code, encodeXeSend(kSfidDataCache1, execLog2, true, dst, 102U,
                                              false, 0U, msgDesc, 0U, false, 0x40U | sbid));
                swsb.markOutOfOrderWrite(dst, regSpan, sbid);
                maxUsedGrf = std::max(maxUsedGrf, dst + regSpan);
                break;
            }

            case IrOp::StoreBuffer: {
                const uint32_t bti = (fn.stage == ShaderStage::Compute)
                                   ? (inst.imm0 & 0xFU)
                                   : (16U + (inst.imm0 & 0xFU));
                maxBti = std::max(maxBti, bti);
                const uint32_t idxGrf = lookupGrf(inst.src[0]);
                const uint32_t valGrf = lookupGrf(inst.src[1]);
                const uint32_t d0 = swsb.waitBeforeRead(code, idxGrf, regSpan);
                const uint32_t d1 = swsb.waitBeforeRead(code, valGrf, regSpan);
                appendInst(code, encodeXeMovGrfImmU32(101U, execLog2, 2U, 0x00U));
                swsb.markInOrderWrite(101U, regSpan);
                appendInst(code, encodeXeBinaryGrf(kEuOpShl, 102U, idxGrf, 101U, execLog2,
                                                   kGenTypeUD, kCondNone, false, d0 ? d0 : 1U));
                swsb.markInOrderWrite(102U, regSpan);
                appendInst(code, encodeXeMovGrfToGrfU32(102U + regSpan, valGrf, execLog2, d1));
                swsb.markInOrderWrite(102U + regSpan, regSpan);
                const uint32_t sbid = swsb.allocSbid();
                const uint32_t simdField = isSimd16 ? 1U : 2U;
                // DC1 untyped surface write: msg_type=9 (bits 17:14), cmask=0xE (R only), mlen=2*regSpan, rlen=0
                const uint32_t msgDesc = ((2U * regSpan) << 25) | (0U << 20) | (9U << 14) |
                                         (simdField << 12) | (0xEU << 8) | (bti & 0xFFU);
                appendInst(code, encodeXeSend(kSfidDataCache1, execLog2, false, 0U, 102U,
                                              false, 0U, msgDesc, 0U, false, 0x40U | sbid));
                // Wait for write source read completion so 102..105 can be reused safely
                appendInst(code, encodeXeSyncNop(0x30U | sbid));
                break;
            }

            case IrOp::SampleTexture4: {
                const uint32_t bti = 4U + (inst.imm0 & 0xFU);
                const uint32_t smp = inst.imm1 & 0xFU;
                maxBti = std::max(maxBti, bti);
                maxSampler = std::max(maxSampler, smp + 1U);
                const uint32_t uGrf = lookupGrf(inst.src[0]);
                const uint32_t vGrf = lookupGrf(inst.src[1]);
                const uint32_t du = swsb.waitBeforeRead(code, uGrf, regSpan);
                const uint32_t dv = swsb.waitBeforeRead(code, vGrf, regSpan);

                // Stage UV into contiguous message payload r104..r(104+2*regSpan-1)
                appendInst(code, encodeXeMovGrfToGrf(104U, uGrf, execLog2, kGenTypeF, kGenTypeF, false, false, du));
                swsb.markInOrderWrite(104U, regSpan);
                appendInst(code, encodeXeMovGrfToGrf(104U + regSpan, vGrf, execLog2, kGenTypeF, kGenTypeF, false, false, dv));
                swsb.markInOrderWrite(104U + regSpan, regSpan);

                // Receive RGBA into contiguous r108..r(108+4*regSpan-1), then unpack to dst vregs
                const uint32_t recvBase = 108U;
                const uint32_t sbid = swsb.allocSbid();
                const uint32_t simdMode = isSimd16 ? 2U : 1U;
                const uint32_t sampleDesc = ((2U * regSpan) << 25) | ((4U * regSpan) << 20) |
                                            (simdMode << 17) | (0U << 12) | ((smp & 0xFU) << 8) | (bti & 0xFFU);
                appendInst(code, encodeXeSend(kSfidSampler, execLog2, true, recvBase, 104U,
                                              false, 0U, sampleDesc, 0U, false, 0x40U | sbid));
                swsb.markOutOfOrderWrite(recvBase, 4U * regSpan, sbid);
                // Wait for sampler response and move into individual SSA destinations
                (void)swsb.waitBeforeRead(code, recvBase, 4U * regSpan);
                const uint32_t outIds[4] = {inst.dst, inst.dstExtra[0], inst.dstExtra[1], inst.dstExtra[2]};
                for (uint32_t c = 0; c < 4U; ++c) {
                    if (outIds[c] != 0U) {
                        const uint32_t d = allocGrfFor(outIds[c]);
                        appendInst(code, encodeXeMovGrfToGrf(d, recvBase + c * regSpan, execLog2,
                                                             kGenTypeF, kGenTypeF, false, false, 0x00U));
                        swsb.markInOrderWrite(d, regSpan);
                        maxUsedGrf = std::max(maxUsedGrf, d + regSpan);
                    }
                }
                break;
            }

            case IrOp::StorePosition: {
                for (uint32_t c = 0; c < 4U; ++c) {
                    vsPosRegs[c] = lookupGrf(inst.src[c]);
                }
                hasVsPos = true;
                break;
            }

            case IrOp::StoreVarying: {
                const uint32_t vIdx = inst.imm0 & 0x3U;
                for (uint32_t c = 0; c < 4U; ++c) {
                    vsVarRegs[vIdx][c] = lookupGrf(inst.src[c]);
                }
                vsVarCount = std::max(vsVarCount, vIdx + 1U);
                break;
            }

            case IrOp::StoreColor: {
                const uint32_t rtBti = inst.imm0 & 0x7U;
                maxBti = std::max(maxBti, rtBti);
                for (uint32_t c = 0; c < 4U; ++c) {
                    const uint32_t srcG = lookupGrf(inst.src[c]);
                    const uint32_t dep = swsb.waitBeforeRead(code, srcG, regSpan);
                    appendInst(code, encodeXeMovGrfToGrf(112U + c * regSpan, srcG, execLog2,
                                                         kGenTypeF, kGenTypeF, false, false, dep));
                    swsb.markInOrderWrite(112U + c * regSpan, regSpan);
                }
                const uint32_t msgCtrl = isSimd16 ? 0U : 1U; // 0=SIMD16_SINGLE_SOURCE, 1=SIMD8_SINGLE_SOURCE
                const uint32_t rtWriteDesc = ((4U * regSpan) << 25) | (12U << 14) |
                                             (1U << 12) | (msgCtrl << 8) | rtBti;
                appendInst(code, encodeXeSendEot(kSfidRenderCache, execLog2, 112U, rtWriteDesc, 0U, 0x01U));
                emittedEot = true;
                maxUsedGrf = std::max(maxUsedGrf, 112U + 4U * regSpan);
                break;
            }

            default:
                break;
        }
    }

    // Emit stage-appropriate EOT if not already emitted
    if (!emittedEot) {
        if (fn.stage == ShaderStage::Vertex) {
            // Pack VUE message at r100: r100=URB handles (r1), r101..r104=0 header, r105..r108=Pos,
            // followed by up to 4 varyings (4 GRFs each, max mlen=15 per single URB write)
            appendInst(code, encodeXeMovGrfToGrfU32(100U, 1U, 3U, 0x00U));
            for (uint32_t h = 0; h < 4U; ++h) {
                appendInst(code, encodeXeMovGrfImmU32(101U + h, 3U, 0U, 0x00U));
            }
            for (uint32_t c = 0; c < 4U; ++c) {
                if (hasVsPos && vsPosRegs[c] != 0U) {
                    const uint32_t dep = swsb.waitBeforeRead(code, vsPosRegs[c], 1U);
                    appendInst(code, encodeXeMovGrfToGrf(105U + c, vsPosRegs[c], 3U,
                                                         kGenTypeF, kGenTypeF, false, false, dep));
                } else {
                    appendInst(code, encodeXeMovGrfToGrf(105U + c, 2U + c, 3U,
                                                         kGenTypeF, kGenTypeF, false, false, 0x00U));
                }
            }
            uint32_t mlen = 9U;
            if (vsVarCount > 0U) {
                // Pack first varying (4 floats) into r109..r112 (mlen=13 <= 15 max URB write)
                for (uint32_t c = 0; c < 4U; ++c) {
                    if (vsVarRegs[0][c] != 0U) {
                        const uint32_t dep = swsb.waitBeforeRead(code, vsVarRegs[0][c], 1U);
                        appendInst(code, encodeXeMovGrfToGrf(109U + c, vsVarRegs[0][c], 3U,
                                                             kGenTypeF, kGenTypeF, false, false, dep));
                    } else {
                        appendInst(code, encodeXeMovGrfImmF32(109U + c, 3U, 0.0f, 0x00U));
                    }
                }
                mlen = 13U;
            }
            const uint32_t urbDesc = (mlen << 25) | (1U << 19) | 7U;
            appendInst(code, encodeXeSendEot(kSfidUrb, 3U, 100U, urbDesc, 0U, 0x01U));
            maxUsedGrf = std::max(maxUsedGrf, 100U + mlen);
        } else if (fn.stage == ShaderStage::Compute) {
            // GPGPU thread retirement via Thread Spawner EOT (mlen=1, r0 header, opcode=0)
            appendInst(code, encodeXeMovGrfToGrfU32(120U, 0U, 3U, 0x00U));
            const uint32_t tsDesc = (1U << 25) | (1U << 19);
            appendInst(code, encodeXeSendEot(kSfidThreadSpawner, 3U, 120U, tsDesc, 0U, 0x01U));
            maxUsedGrf = std::max(maxUsedGrf, 121U);
        } else {
            // Fallback solid black RT write EOT if fragment shader had no StoreColor
            for (uint32_t c = 0; c < 4U; ++c) {
                appendInst(code, encodeXeMovGrfImmF32(112U + c * regSpan, execLog2,
                                                      (c == 3U) ? 1.0f : 0.0f, 0x00U));
            }
            const uint32_t rtWriteDesc = ((4U * regSpan) << 25) | (12U << 14) | (1U << 12) | 0U;
            appendInst(code, encodeXeSendEot(kSfidRenderCache, execLog2, 112U, rtWriteDesc, 0U, 0x01U));
            maxUsedGrf = std::max(maxUsedGrf, 112U + 4U * regSpan);
        }
    }

    res.grfCount = std::min(128U, (maxUsedGrf + 15U) & ~15U);
    res.samplerCount = maxSampler;
    res.bindingTableCount = maxBti + 1U;
    res.valid = (code.size() >= 4U) && ((code.size() % 4U) == 0U);
    return res;
}

uint32_t decodeEuOpcode(const uint32_t *inst4Dw) {
    return inst4Dw ? (inst4Dw[0] & 0x7FU) : 0U;
}

uint32_t decodeEuSwsb(const uint32_t *inst4Dw) {
    return inst4Dw ? ((inst4Dw[0] >> 8U) & 0xFFU) : 0U;
}

bool decodeEuSendEot(const uint32_t *inst4Dw) {
    if (!inst4Dw || decodeEuOpcode(inst4Dw) != kEuOpSend) {
        return false;
    }
    return ((inst4Dw[1] >> 2U) & 1U) != 0U; // bit 34 overall = bit 2 of dw1
}

std::string disassembleGen12Isa(const std::vector<uint32_t> &dwords) {
    std::string out;
    char buf[160];
    for (size_t i = 0; i + 3U < dwords.size(); i += 4U) {
        const uint32_t *inst = &dwords[i];
        const uint32_t op = decodeEuOpcode(inst);
        const uint32_t swsb = decodeEuSwsb(inst);
        const uint32_t execLog2 = (inst[0] >> 16U) & 0x7U;
        const uint32_t simd = 1U << execLog2;
        const char *name = "op";
        switch (op) {
            case kEuOpSync: name = "sync.nop"; break;
            case kEuOpMov:  name = "mov"; break;
            case kEuOpAdd:  name = "add"; break;
            case kEuOpMul:  name = "mul"; break;
            case kEuOpSel:  name = "sel"; break;
            case kEuOpCmp:  name = "cmp"; break;
            case kEuOpAnd:  name = "and"; break;
            case kEuOpOr:   name = "or"; break;
            case kEuOpXor:  name = "xor"; break;
            case kEuOpShl:  name = "shl"; break;
            case kEuOpShr:  name = "shr"; break;
            case kEuOpAsr:  name = "asr"; break;
            case kEuOpMath: name = "math"; break;
            case kEuOpSend: name = decodeEuSendEot(inst) ? "send.eot" : "send"; break;
            case kEuOpNop:  name = "nop"; break;
            default: break;
        }
        std::snprintf(buf, sizeof(buf), "%04zu: %-8s (%u) swsb=0x%02x  [%08x %08x %08x %08x]\n",
                      i / 4U, name, simd, swsb, inst[0], inst[1], inst[2], inst[3]);
        out += buf;
    }
    return out;
}

} // namespace IntelXe::Gen12
