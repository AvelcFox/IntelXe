#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace IntelXe::Gen12 {

enum class ShaderStage : uint8_t {
    Vertex = 0,
    Fragment = 1,
    Compute = 2,
};

enum class IrType : uint8_t {
    Void = 0,
    Float32,
    Int32,
    Uint32,
    Bool,
};

enum class IrOp : uint8_t {
    Nop = 0,
    ConstF32,
    ConstI32,
    ConstU32,
    Mov,

    // Float ALU
    FAdd,
    FSub,
    FMul,
    FDiv,
    FMin,
    FMax,
    FNeg,
    FAbs,
    FRcp,
    FSqrt,
    FRsq,
    FSin,
    FCos,
    FExp2,
    FLog2,
    FPow,

    // Integer / Bitwise ALU
    IAdd,
    ISub,
    IMul,
    BitAnd,
    BitOr,
    BitXor,
    Shl,
    ShrU,
    ShrS,

    // Type conversions
    IToF,
    UToF,
    FToI,
    FToU,

    // Comparisons & Select
    CmpLt,
    CmpLe,
    CmpGt,
    CmpGe,
    CmpEq,
    CmpNe,
    Select,

    // Structured control flow
    If,
    Else,
    EndIf,
    Loop,
    BreakIf,
    EndLoop,

    // Stage I/O & Memory / Texture
    LoadVertexInput, // imm0 = attrIndex, imm1 = component (0..3)
    LoadStageIn,     // imm0 = varyingIndex, imm1 = component (0..3)
    LoadThreadId,    // imm0 = axis (0=x, 1=y, 2=z)
    LoadUniform,     // imm0 = bufferIndex, imm1 = dwordOffset
    LoadBuffer,      // imm0 = bufferIndex, src[0] = elementIndex (dword index)
    StoreBuffer,     // imm0 = bufferIndex, src[0] = elementIndex, src[1] = value
    SampleTexture4,  // imm0 = texIndex, imm1 = samplerIndex, src[0]=u, src[1]=v -> dst, dst1, dst2, dst3
    StorePosition,   // src[0..3] = x, y, z, w
    StoreVarying,    // imm0 = varyingIndex, src[0..3] = x, y, z, w
    StoreColor,      // imm0 = rtIndex, src[0..3] = r, g, b, a
};

struct IrInst {
    IrOp op = IrOp::Nop;
    IrType type = IrType::Float32;
    uint32_t dst = 0;      // Primary SSA virtual register (0 = none)
    uint32_t dstExtra[3] {}; // Additional results for SampleTexture4 (G, B, A)
    uint32_t src[4] {};    // Source SSA virtual registers
    uint32_t imm0 = 0;     // Immediate payload (float bits for ConstF32, index for I/O)
    uint32_t imm1 = 0;
};

struct IrResourceBinding {
    enum class Kind : uint8_t {
        Buffer = 0,
        Texture2D = 1,
        Sampler = 2,
    };
    Kind kind = Kind::Buffer;
    uint32_t metalIndex = 0;
    uint32_t bti = 0;
    bool writable = false;
};

struct IrFunction {
    std::string name;
    ShaderStage stage = ShaderStage::Fragment;
    uint32_t nextVreg = 1U;
    std::vector<IrInst> instructions;
    std::vector<IrResourceBinding> bindings;
    uint32_t vertexInputCount = 0;
    uint32_t varyingCount = 0;
    uint32_t colorTargetCount = 1;
    uint32_t pushConstantDwords = 0;
    bool usesSampler = false;
    bool usesStorageWrite = false;
    bool valid = false;
    std::string error;

    uint32_t allocVreg() { return nextVreg++; }

    uint32_t findOrAddBinding(IrResourceBinding::Kind kind, uint32_t metalIndex, bool writable = false);
    uint32_t emit(const IrInst &inst);
    uint32_t emitConstF32(float v);
    uint32_t emitConstU32(uint32_t v);
    uint32_t emitConstI32(int32_t v);
    uint32_t emitUnary(IrOp op, IrType type, uint32_t s0);
    uint32_t emitBinary(IrOp op, IrType type, uint32_t s0, uint32_t s1);
    uint32_t emitSelect(IrType type, uint32_t cond, uint32_t tVal, uint32_t fVal);
};

// Performs constant folding and simple dead-code elimination on an IrFunction.
void optimizeShaderIr(IrFunction &fn);

// Human-readable IR dump for diagnostics and unit tests.
std::string dumpShaderIr(const IrFunction &fn);

} // namespace IntelXe::Gen12
