#include "IntelXeShaderIR.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace IntelXe::Gen12 {

namespace {

inline uint32_t f32ToU32(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

inline float u32ToF32(uint32_t u) {
    float f = 0.0f;
    std::memcpy(&f, &u, sizeof(f));
    return f;
}

const char *opName(IrOp op) {
    switch (op) {
        case IrOp::Nop: return "nop";
        case IrOp::ConstF32: return "const.f32";
        case IrOp::ConstI32: return "const.i32";
        case IrOp::ConstU32: return "const.u32";
        case IrOp::Mov: return "mov";
        case IrOp::FAdd: return "fadd";
        case IrOp::FSub: return "fsub";
        case IrOp::FMul: return "fmul";
        case IrOp::FDiv: return "fdiv";
        case IrOp::FMin: return "fmin";
        case IrOp::FMax: return "fmax";
        case IrOp::FNeg: return "fneg";
        case IrOp::FAbs: return "fabs";
        case IrOp::FRcp: return "frcp";
        case IrOp::FSqrt: return "fsqrt";
        case IrOp::FRsq: return "frsq";
        case IrOp::FSin: return "fsin";
        case IrOp::FCos: return "fcos";
        case IrOp::FExp2: return "fexp2";
        case IrOp::FLog2: return "flog2";
        case IrOp::FPow: return "fpow";
        case IrOp::IAdd: return "iadd";
        case IrOp::ISub: return "isub";
        case IrOp::IMul: return "imul";
        case IrOp::BitAnd: return "and";
        case IrOp::BitOr: return "or";
        case IrOp::BitXor: return "xor";
        case IrOp::Shl: return "shl";
        case IrOp::ShrU: return "shru";
        case IrOp::ShrS: return "shrs";
        case IrOp::IToF: return "itof";
        case IrOp::UToF: return "utof";
        case IrOp::FToI: return "ftoi";
        case IrOp::FToU: return "ftou";
        case IrOp::CmpLt: return "cmp.lt";
        case IrOp::CmpLe: return "cmp.le";
        case IrOp::CmpGt: return "cmp.gt";
        case IrOp::CmpGe: return "cmp.ge";
        case IrOp::CmpEq: return "cmp.eq";
        case IrOp::CmpNe: return "cmp.ne";
        case IrOp::Select: return "select";
        case IrOp::If: return "if";
        case IrOp::Else: return "else";
        case IrOp::EndIf: return "endif";
        case IrOp::Loop: return "loop";
        case IrOp::BreakIf: return "break.if";
        case IrOp::EndLoop: return "endloop";
        case IrOp::LoadVertexInput: return "ld.vin";
        case IrOp::LoadStageIn: return "ld.stagein";
        case IrOp::LoadThreadId: return "ld.tid";
        case IrOp::LoadUniform: return "ld.uniform";
        case IrOp::LoadBuffer: return "ld.buf";
        case IrOp::StoreBuffer: return "st.buf";
        case IrOp::SampleTexture4: return "sample4";
        case IrOp::StorePosition: return "st.pos";
        case IrOp::StoreVarying: return "st.var";
        case IrOp::StoreColor: return "st.color";
    }
    return "unknown";
}

bool hasSideEffect(IrOp op) {
    switch (op) {
        case IrOp::If:
        case IrOp::Else:
        case IrOp::EndIf:
        case IrOp::Loop:
        case IrOp::BreakIf:
        case IrOp::EndLoop:
        case IrOp::StoreBuffer:
        case IrOp::StorePosition:
        case IrOp::StoreVarying:
        case IrOp::StoreColor:
            return true;
        default:
            return false;
    }
}

} // namespace

uint32_t IrFunction::findOrAddBinding(IrResourceBinding::Kind kind, uint32_t metalIndex, bool writable) {
    for (auto &b : bindings) {
        if (b.kind == kind && b.metalIndex == metalIndex) {
            if (writable) {
                b.writable = true;
            }
            return b.bti;
        }
    }
    // BTI layout convention:
    //   0..3   : Render targets (Fragment) or general buffers (Compute)
    //   4..15  : Textures (4 + metalIndex)
    //   16..31 : Storage/Uniform Buffers (16 + metalIndex)
    //   Samplers use sampler table index = metalIndex directly.
    uint32_t bti = metalIndex;
    if (kind == IrResourceBinding::Kind::Texture2D) {
        bti = 4U + (metalIndex & 0xFU);
        usesSampler = true;
    } else if (kind == IrResourceBinding::Kind::Buffer) {
        bti = (stage == ShaderStage::Compute) ? (metalIndex & 0xFU) : (16U + (metalIndex & 0xFU));
    }
    if (writable) {
        usesStorageWrite = true;
    }
    IrResourceBinding nb {};
    nb.kind = kind;
    nb.metalIndex = metalIndex;
    nb.bti = bti;
    nb.writable = writable;
    bindings.push_back(nb);
    return bti;
}

uint32_t IrFunction::emit(const IrInst &inst) {
    instructions.push_back(inst);
    return inst.dst;
}

uint32_t IrFunction::emitConstF32(float v) {
    IrInst i {};
    i.op = IrOp::ConstF32;
    i.type = IrType::Float32;
    i.dst = allocVreg();
    i.imm0 = f32ToU32(v);
    return emit(i);
}

uint32_t IrFunction::emitConstU32(uint32_t v) {
    IrInst i {};
    i.op = IrOp::ConstU32;
    i.type = IrType::Uint32;
    i.dst = allocVreg();
    i.imm0 = v;
    return emit(i);
}

uint32_t IrFunction::emitConstI32(int32_t v) {
    IrInst i {};
    i.op = IrOp::ConstI32;
    i.type = IrType::Int32;
    i.dst = allocVreg();
    i.imm0 = static_cast<uint32_t>(v);
    return emit(i);
}

uint32_t IrFunction::emitUnary(IrOp op, IrType type, uint32_t s0) {
    IrInst i {};
    i.op = op;
    i.type = type;
    i.dst = allocVreg();
    i.src[0] = s0;
    return emit(i);
}

uint32_t IrFunction::emitBinary(IrOp op, IrType type, uint32_t s0, uint32_t s1) {
    IrInst i {};
    i.op = op;
    i.type = type;
    i.dst = allocVreg();
    i.src[0] = s0;
    i.src[1] = s1;
    return emit(i);
}

uint32_t IrFunction::emitSelect(IrType type, uint32_t cond, uint32_t tVal, uint32_t fVal) {
    IrInst i {};
    i.op = IrOp::Select;
    i.type = type;
    i.dst = allocVreg();
    i.src[0] = cond;
    i.src[1] = tVal;
    i.src[2] = fVal;
    return emit(i);
}

void optimizeShaderIr(IrFunction &fn) {
    // Pass 1: Constant folding for pure straight-line scalar ops (only outside loops)
    std::unordered_map<uint32_t, float> constF;
    std::unordered_map<uint32_t, uint32_t> constU;
    uint32_t cfDepth = 0U;

    for (auto &inst : fn.instructions) {
        if (inst.op == IrOp::If || inst.op == IrOp::Loop) {
            ++cfDepth;
            continue;
        }
        if (inst.op == IrOp::EndIf || inst.op == IrOp::EndLoop) {
            if (cfDepth > 0U) {
                --cfDepth;
            }
            continue;
        }
        if (cfDepth != 0U) {
            continue;
        }

        if (inst.op == IrOp::ConstF32 && inst.dst != 0U) {
            constF[inst.dst] = u32ToF32(inst.imm0);
            continue;
        }
        if ((inst.op == IrOp::ConstU32 || inst.op == IrOp::ConstI32) && inst.dst != 0U) {
            constU[inst.dst] = inst.imm0;
            continue;
        }
        if (inst.op == IrOp::Mov && inst.dst != 0U) {
            auto itF = constF.find(inst.src[0]);
            if (itF != constF.end()) {
                inst.op = IrOp::ConstF32;
                inst.imm0 = f32ToU32(itF->second);
                inst.src[0] = 0U;
                constF[inst.dst] = itF->second;
            }
            continue;
        }

        auto it0 = constF.find(inst.src[0]);
        auto it1 = constF.find(inst.src[1]);
        if (it0 != constF.end() && it1 != constF.end()) {
            float folded = 0.0f;
            bool ok = true;
            switch (inst.op) {
                case IrOp::FAdd: folded = it0->second + it1->second; break;
                case IrOp::FSub: folded = it0->second - it1->second; break;
                case IrOp::FMul: folded = it0->second * it1->second; break;
                case IrOp::FDiv:
                    if (it1->second != 0.0f) {
                        folded = it0->second / it1->second;
                    } else {
                        ok = false;
                    }
                    break;
                case IrOp::FMin: folded = std::min(it0->second, it1->second); break;
                case IrOp::FMax: folded = std::max(it0->second, it1->second); break;
                default: ok = false; break;
            }
            if (ok && inst.dst != 0U) {
                inst.op = IrOp::ConstF32;
                inst.type = IrType::Float32;
                inst.src[0] = 0U;
                inst.src[1] = 0U;
                inst.imm0 = f32ToU32(folded);
                constF[inst.dst] = folded;
            }
        } else if (it0 != constF.end()) {
            float folded = 0.0f;
            bool ok = true;
            switch (inst.op) {
                case IrOp::FNeg: folded = -it0->second; break;
                case IrOp::FAbs: folded = std::fabs(it0->second); break;
                default: ok = false; break;
            }
            if (ok && inst.dst != 0U) {
                inst.op = IrOp::ConstF32;
                inst.type = IrType::Float32;
                inst.src[0] = 0U;
                inst.imm0 = f32ToU32(folded);
                constF[inst.dst] = folded;
            }
        }
    }

    // Pass 2: Backward liveness & dead-code elimination
    std::vector<uint8_t> live(fn.nextVreg + 1U, 0U);
    std::vector<uint8_t> keep(fn.instructions.size(), 0U);
    for (size_t idx = fn.instructions.size(); idx > 0U; --idx) {
        const auto &inst = fn.instructions[idx - 1U];
        bool needed = hasSideEffect(inst.op);
        if (!needed && inst.dst != 0U && inst.dst < live.size() && live[inst.dst]) {
            needed = true;
        }
        if (!needed && inst.op == IrOp::SampleTexture4) {
            for (uint32_t d : inst.dstExtra) {
                if (d != 0U && d < live.size() && live[d]) {
                    needed = true;
                    break;
                }
            }
        }
        if (needed) {
            keep[idx - 1U] = 1U;
            for (uint32_t s : inst.src) {
                if (s != 0U && s < live.size()) {
                    live[s] = 1U;
                }
            }
        }
    }

    std::vector<IrInst> compacted;
    compacted.reserve(fn.instructions.size());
    for (size_t i = 0; i < fn.instructions.size(); ++i) {
        if (keep[i]) {
            compacted.push_back(fn.instructions[i]);
        }
    }
    fn.instructions = std::move(compacted);
}

std::string dumpShaderIr(const IrFunction &fn) {
    std::string out;
    char buf[256];
    const char *stName = (fn.stage == ShaderStage::Vertex) ? "vertex"
                       : (fn.stage == ShaderStage::Fragment) ? "fragment" : "compute";
    std::snprintf(buf, sizeof(buf), "shader %s %s (vregs=%u, insts=%zu)\n",
                  stName, fn.name.c_str(), fn.nextVreg, fn.instructions.size());
    out += buf;
    for (const auto &inst : fn.instructions) {
        if (inst.op == IrOp::ConstF32) {
            std::snprintf(buf, sizeof(buf), "  v%u = const.f32 %.6g\n",
                          inst.dst, static_cast<double>(u32ToF32(inst.imm0)));
        } else if (inst.op == IrOp::SampleTexture4) {
            std::snprintf(buf, sizeof(buf), "  (v%u,v%u,v%u,v%u) = sample4 tex=%u smp=%u uv=(v%u,v%u)\n",
                          inst.dst, inst.dstExtra[0], inst.dstExtra[1], inst.dstExtra[2],
                          inst.imm0, inst.imm1, inst.src[0], inst.src[1]);
        } else if (inst.dst != 0U) {
            std::snprintf(buf, sizeof(buf), "  v%u = %s v%u, v%u, v%u [imm=%u,%u]\n",
                          inst.dst, opName(inst.op), inst.src[0], inst.src[1], inst.src[2],
                          inst.imm0, inst.imm1);
        } else {
            std::snprintf(buf, sizeof(buf), "  %s v%u, v%u, v%u, v%u [imm=%u,%u]\n",
                          opName(inst.op), inst.src[0], inst.src[1], inst.src[2], inst.src[3],
                          inst.imm0, inst.imm1);
        }
        out += buf;
    }
    return out;
}

} // namespace IntelXe::Gen12
