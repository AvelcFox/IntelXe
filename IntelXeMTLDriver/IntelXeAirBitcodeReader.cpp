#include "IntelXeAirBitcodeReader.hpp"

#include <algorithm>
#include <cstring>
#include <functional>
#include <unordered_map>

namespace IntelXe::Gen12 {

namespace {

inline uint16_t readLe16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t readLe32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint32_t readBe32(const uint8_t *p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           (static_cast<uint32_t>(p[3]));
}

inline uint64_t readLe64(const uint8_t *p) {
    return static_cast<uint64_t>(readLe32(p)) |
           (static_cast<uint64_t>(readLe32(p + 4)) << 32);
}

// Bounds-checked LLVM Bitstream reader
class BitStreamReader {
public:
    BitStreamReader(const uint8_t *data, size_t size) : fData(data), fSize(size) {}

    bool atEnd() const { return fBitPos >= fSize * 8ULL; }
    bool failed() const { return fFailed; }
    uint64_t bitPos() const { return fBitPos; }

    uint64_t readBits(uint32_t numBits) {
        if (numBits == 0U) return 0ULL;
        if (numBits > 64U || fBitPos + numBits > fSize * 8ULL) {
            fFailed = true;
            return 0ULL;
        }
        uint64_t val = 0ULL;
        for (uint32_t i = 0; i < numBits; ++i) {
            const uint64_t byteIdx = (fBitPos + i) >> 3;
            const uint32_t bitIdx = static_cast<uint32_t>((fBitPos + i) & 7ULL);
            const uint64_t bit = (fData[byteIdx] >> bitIdx) & 1ULL;
            val |= (bit << i);
        }
        fBitPos += numBits;
        return val;
    }

    uint64_t readVbr(uint32_t width) {
        if (width < 2U || width > 32U) {
            fFailed = true;
            return 0ULL;
        }
        const uint64_t contBit = 1ULL << (width - 1U);
        const uint64_t valMask = contBit - 1ULL;
        uint64_t result = 0ULL;
        uint32_t shift = 0U;
        for (uint32_t guard = 0; guard < 16U; ++guard) {
            const uint64_t piece = readBits(width);
            if (fFailed) return 0ULL;
            if (shift < 64U) {
                result |= ((piece & valMask) << shift);
            }
            if ((piece & contBit) == 0ULL) {
                return result;
            }
            shift += (width - 1U);
        }
        fFailed = true;
        return 0ULL;
    }

    void alignTo32() {
        const uint64_t rem = fBitPos & 31ULL;
        if (rem != 0ULL) {
            const uint64_t skip = 32ULL - rem;
            if (fBitPos + skip > fSize * 8ULL) {
                fFailed = true;
                return;
            }
            fBitPos += skip;
        }
    }

    bool skipBits(uint64_t bits) {
        if (fBitPos + bits > fSize * 8ULL) {
            fFailed = true;
            return false;
        }
        fBitPos += bits;
        return true;
    }

private:
    const uint8_t *fData = nullptr;
    size_t fSize = 0;
    uint64_t fBitPos = 0;
    bool fFailed = false;
};

enum class AbbrevOpKind : uint8_t {
    Literal = 0,
    Fixed = 1,
    Vbr = 2,
    Array = 3,
    Char6 = 4,
    Blob = 5,
};

struct AbbrevOp {
    AbbrevOpKind kind = AbbrevOpKind::Literal;
    uint64_t value = 0;
};

struct AbbrevDef {
    std::vector<AbbrevOp> ops;
};

char decodeChar6(uint32_t v) {
    if (v < 26U) return static_cast<char>('a' + v);
    if (v < 52U) return static_cast<char>('A' + (v - 26U));
    if (v < 62U) return static_cast<char>('0' + (v - 52U));
    if (v == 62U) return '.';
    return '_';
}

// LLVM Bitcode standard block IDs
constexpr uint32_t kBlockInfoId      = 0U;
constexpr uint32_t kModuleBlockId    = 8U;
constexpr uint32_t kConstantsBlockId = 11U;
constexpr uint32_t kFunctionBlockId  = 12U;
constexpr uint32_t kValueSymtabId    = 14U;
constexpr uint32_t kTypeBlockIdNew   = 17U;

// Standard LLVM record IDs
constexpr uint32_t kCstCodeNull      = 1U;
constexpr uint32_t kCstCodeInteger   = 4U;
constexpr uint32_t kCstCodeFloat     = 6U;
constexpr uint32_t kVstCodeEntry     = 1U;
constexpr uint32_t kVstCodeFnEntry   = 4U;

constexpr uint32_t kFuncCodeBinop          = 2U;
constexpr uint32_t kFuncCodeCast           = 3U;
constexpr uint32_t kFuncCodeExtractElem    = 6U;
constexpr uint32_t kFuncCodeInsertElem     = 7U;
constexpr uint32_t kFuncCodeRet            = 10U;
constexpr uint32_t kFuncCodeLoad           = 20U;
constexpr uint32_t kFuncCodeStore          = 24U;
constexpr uint32_t kFuncCodeExtractVal     = 26U;
constexpr uint32_t kFuncCodeInsertVal      = 27U;
constexpr uint32_t kFuncCodeCmp2           = 28U;
constexpr uint32_t kFuncCodeVSelect        = 29U;
constexpr uint32_t kFuncCodeCall           = 34U;

struct DecodedConstant {
    bool isFloat = true;
    uint32_t rawBits = 0U;
};

bool parseLlvmBitcodeModule(const uint8_t *data, size_t size,
                            const std::string &targetFunc,
                            ShaderStage hintStage,
                            IrFunction &outIr,
                            std::string &outDiag) {
    if (!data || size < 8U) {
        outDiag = "Bitcode payload too small";
        return false;
    }

    size_t startOffset = 0;
    size_t payloadSize = size;
    // Handle LLVM Bitcode Wrapper (0x0B17C0DE little-endian)
    if (size >= 20U && readLe32(data) == 0x0B17C0DEU) {
        const uint32_t bcOff = readLe32(data + 8U);
        const uint32_t bcLen = readLe32(data + 12U);
        if (bcOff < size && bcLen >= 4U && static_cast<size_t>(bcOff) + bcLen <= size) {
            startOffset = bcOff;
            payloadSize = bcLen;
        }
    }

    const uint8_t *bc = data + startOffset;
    if (payloadSize < 4U || bc[0] != 0x42U || bc[1] != 0x43U || bc[2] != 0xC0U || bc[3] != 0xDEU) {
        outDiag = "Missing LLVM bitcode magic (BC\\xc0\\xde)";
        return false;
    }

    BitStreamReader bs(bc + 4U, payloadSize - 4U);

    std::unordered_map<uint32_t, std::vector<AbbrevDef>> blockInfoAbbrevs;
    std::unordered_map<uint32_t, std::string> valueSymtab;
    std::vector<DecodedConstant> constants;

    outIr = IrFunction {};
    outIr.name = targetFunc.empty() ? "air_main" : targetFunc;
    outIr.stage = hintStage;

    uint32_t parsedInstCount = 0U;
    uint32_t functionIndex = 0U;
    bool decodedTargetFunction = false;

    auto readAbbrevDef = [&]() -> AbbrevDef {
        AbbrevDef def {};
        const uint64_t numOps = bs.readVbr(5U);
        for (uint64_t i = 0; i < numOps && !bs.failed() && i < 64U; ++i) {
            const uint64_t isLit = bs.readBits(1U);
            if (isLit) {
                AbbrevOp op {};
                op.kind = AbbrevOpKind::Literal;
                op.value = bs.readVbr(8U);
                def.ops.push_back(op);
            } else {
                const uint64_t enc = bs.readBits(3U);
                AbbrevOp op {};
                switch (enc) {
                    case 1U: op.kind = AbbrevOpKind::Fixed; op.value = bs.readVbr(5U); break;
                    case 2U: op.kind = AbbrevOpKind::Vbr;   op.value = bs.readVbr(5U); break;
                    case 3U: op.kind = AbbrevOpKind::Array; break;
                    case 4U: op.kind = AbbrevOpKind::Char6; break;
                    case 5U: op.kind = AbbrevOpKind::Blob;  break;
                    default: break;
                }
                def.ops.push_back(op);
            }
        }
        return def;
    };

    auto readAbbrevRecord = [&](const AbbrevDef &def, uint32_t &outCode, std::vector<uint64_t> &ops) -> bool {
        ops.clear();
        std::vector<uint64_t> all;
        for (size_t i = 0; i < def.ops.size() && !bs.failed(); ++i) {
            const auto &op = def.ops[i];
            switch (op.kind) {
                case AbbrevOpKind::Literal:
                    all.push_back(op.value);
                    break;
                case AbbrevOpKind::Fixed:
                    all.push_back(bs.readBits(static_cast<uint32_t>(op.value)));
                    break;
                case AbbrevOpKind::Vbr:
                    all.push_back(bs.readVbr(static_cast<uint32_t>(op.value)));
                    break;
                case AbbrevOpKind::Char6:
                    all.push_back(static_cast<uint64_t>(decodeChar6(static_cast<uint32_t>(bs.readBits(6U)))));
                    break;
                case AbbrevOpKind::Array: {
                    if (i + 1 >= def.ops.size()) return false;
                    const auto &elemOp = def.ops[++i];
                    const uint64_t count = bs.readVbr(6U);
                    for (uint64_t k = 0; k < count && !bs.failed() && k < 4096U; ++k) {
                        if (elemOp.kind == AbbrevOpKind::Fixed) {
                            all.push_back(bs.readBits(static_cast<uint32_t>(elemOp.value)));
                        } else if (elemOp.kind == AbbrevOpKind::Vbr) {
                            all.push_back(bs.readVbr(static_cast<uint32_t>(elemOp.value)));
                        } else if (elemOp.kind == AbbrevOpKind::Char6) {
                            all.push_back(static_cast<uint64_t>(decodeChar6(static_cast<uint32_t>(bs.readBits(6U)))));
                        }
                    }
                    break;
                }
                case AbbrevOpKind::Blob: {
                    const uint64_t numBytes = bs.readVbr(6U);
                    bs.alignTo32();
                    if (!bs.skipBits(numBytes * 8ULL)) return false;
                    bs.alignTo32();
                    break;
                }
            }
        }
        if (bs.failed() || all.empty()) return false;
        outCode = static_cast<uint32_t>(all[0]);
        for (size_t i = 1; i < all.size(); ++i) ops.push_back(all[i]);
        return true;
    };

    // Map LLVM relative/absolute value IDs inside a function block to SSA vregs (up to 4 lanes)
    struct AirVal {
        uint32_t lanes = 1;
        uint32_t regs[4] {};
        IrType type = IrType::Float32;
    };

    std::function<bool(uint32_t, uint32_t)> parseBlock = [&](uint32_t blockId, uint32_t abbrevWidth) -> bool {
        std::vector<AbbrevDef> localAbbrevs;
        if (blockInfoAbbrevs.count(blockId)) {
            localAbbrevs = blockInfoAbbrevs[blockId];
        }

        uint32_t currentBlockInfoTarget = 0U;
        std::vector<AirVal> fnValues;
        if (blockId == kFunctionBlockId) {
            // Seed function constants & synthetic stage inputs into value table
            for (const auto &c : constants) {
                AirVal av {};
                av.lanes = 1U;
                av.type = c.isFloat ? IrType::Float32 : IrType::Uint32;
                if (c.isFloat) {
                    float f = 0.0f;
                    std::memcpy(&f, &c.rawBits, sizeof(f));
                    av.regs[0] = outIr.emitConstF32(f);
                } else {
                    av.regs[0] = outIr.emitConstU32(c.rawBits);
                }
                fnValues.push_back(av);
            }
        }

        auto getVal = [&](uint64_t relOrAbsId) -> AirVal {
            const size_t curCount = fnValues.size();
            // LLVM bitcode uses relative IDs inside FUNCTION_BLOCK (curValId - op)
            if (relOrAbsId > 0U && relOrAbsId <= curCount) {
                return fnValues[curCount - static_cast<size_t>(relOrAbsId)];
            }
            if (relOrAbsId < curCount) {
                return fnValues[static_cast<size_t>(relOrAbsId)];
            }
            AirVal fallback {};
            fallback.lanes = 1U;
            fallback.regs[0] = outIr.emitConstF32(0.0f);
            return fallback;
        };

        while (!bs.atEnd() && !bs.failed()) {
            const uint32_t abbrevId = static_cast<uint32_t>(bs.readBits(abbrevWidth));
            if (bs.failed()) return false;

            if (abbrevId == 0U) { // END_BLOCK
                bs.alignTo32();
                return true;
            }
            if (abbrevId == 1U) { // ENTER_SUBBLOCK
                const uint32_t subId = static_cast<uint32_t>(bs.readVbr(8U));
                const uint32_t subAbbrevWidth = static_cast<uint32_t>(bs.readVbr(4U));
                bs.alignTo32();
                const uint64_t blockLenDwords = bs.readBits(32U);
                const uint64_t blockStartBits = bs.bitPos();
                const uint64_t blockEndBits = blockStartBits + blockLenDwords * 32ULL;

                if (subId == kBlockInfoId || subId == kModuleBlockId ||
                    subId == kConstantsBlockId || subId == kValueSymtabId ||
                    subId == kTypeBlockIdNew || subId == kFunctionBlockId) {
                    if (subId == kFunctionBlockId) {
                        const bool parseThis = !decodedTargetFunction ||
                                               (valueSymtab.count(functionIndex) &&
                                                valueSymtab[functionIndex] == targetFunc);
                        if (parseThis) {
                            if (decodedTargetFunction) {
                                // Reset IR to decode the exact named target function
                                outIr.instructions.clear();
                                outIr.nextVreg = 1U;
                                parsedInstCount = 0U;
                            }
                            if (!parseBlock(subId, subAbbrevWidth)) {
                                return false;
                            }
                            if (parsedInstCount > 0U) {
                                decodedTargetFunction = true;
                            }
                        } else {
                            if (!bs.skipBits(blockLenDwords * 32ULL)) return false;
                        }
                        ++functionIndex;
                    } else {
                        if (!parseBlock(subId, subAbbrevWidth)) {
                            return false;
                        }
                    }
                    // Ensure alignment to exact declared subblock boundary
                    if (bs.bitPos() < blockEndBits) {
                        if (!bs.skipBits(blockEndBits - bs.bitPos())) return false;
                    }
                } else {
                    if (!bs.skipBits(blockLenDwords * 32ULL)) return false;
                }
                continue;
            }
            if (abbrevId == 2U) { // DEFINE_ABBREV
                AbbrevDef def = readAbbrevDef();
                if (bs.failed()) return false;
                if (blockId == kBlockInfoId) {
                    blockInfoAbbrevs[currentBlockInfoTarget].push_back(std::move(def));
                } else {
                    localAbbrevs.push_back(std::move(def));
                }
                continue;
            }

            uint32_t recCode = 0U;
            std::vector<uint64_t> ops;
            if (abbrevId == 3U) { // UNABBREV_RECORD
                recCode = static_cast<uint32_t>(bs.readVbr(6U));
                const uint64_t numOps = bs.readVbr(6U);
                for (uint64_t k = 0; k < numOps && !bs.failed() && k < 4096U; ++k) {
                    ops.push_back(bs.readVbr(6U));
                }
                if (bs.failed()) return false;
            } else {
                const uint32_t idx = abbrevId - 4U;
                if (idx >= localAbbrevs.size()) {
                    outDiag = "Unknown LLVM abbreviation ID";
                    return false;
                }
                if (!readAbbrevRecord(localAbbrevs[idx], recCode, ops)) {
                    return false;
                }
            }

            if (blockId == kBlockInfoId) {
                if (recCode == 1U && !ops.empty()) { // SETBID
                    currentBlockInfoTarget = static_cast<uint32_t>(ops[0]);
                }
                continue;
            }

            if (blockId == kConstantsBlockId) {
                if (recCode == kCstCodeNull) {
                    constants.push_back({true, 0U});
                } else if (recCode == kCstCodeFloat && !ops.empty()) {
                    constants.push_back({true, static_cast<uint32_t>(ops[0] & 0xFFFFFFFFULL)});
                } else if (recCode == kCstCodeInteger && !ops.empty()) {
                    // LLVM signed VBR encoding: lsb = sign
                    const uint64_t raw = ops[0];
                    const int64_t sv = (raw & 1ULL) ? -static_cast<int64_t>(raw >> 1)
                                                    : static_cast<int64_t>(raw >> 1);
                    constants.push_back({false, static_cast<uint32_t>(sv)});
                }
                continue;
            }

            if (blockId == kValueSymtabId) {
                if ((recCode == kVstCodeEntry || recCode == kVstCodeFnEntry) && ops.size() >= 2U) {
                    const uint32_t valId = static_cast<uint32_t>(ops[0]);
                    const size_t nameStart = (recCode == kVstCodeFnEntry && ops.size() >= 3U) ? 2U : 1U;
                    std::string sym;
                    for (size_t k = nameStart; k < ops.size(); ++k) {
                        const char ch = static_cast<char>(ops[k] & 0xFFU);
                        if (ch == '\0') break;
                        sym.push_back(ch);
                    }
                    if (!sym.empty()) {
                        valueSymtab[valId] = sym;
                    }
                }
                continue;
            }

            if (blockId == kFunctionBlockId) {
                if (recCode == kFuncCodeBinop && ops.size() >= 3U) {
                    const AirVal lhs = getVal(ops[0]);
                    const AirVal rhs = getVal(ops[1]);
                    const uint32_t binOpcode = static_cast<uint32_t>(ops[2]);
                    IrOp irOp = IrOp::FAdd;
                    IrType resTy = IrType::Float32;
                    switch (binOpcode) {
                        case 0U: irOp = IrOp::FAdd; break;
                        case 1U: irOp = IrOp::FSub; break;
                        case 2U: irOp = IrOp::FMul; break;
                        case 3U:
                        case 4U:
                        case 5U: irOp = IrOp::FDiv; break;
                        case 8U: irOp = IrOp::Shl;  resTy = IrType::Uint32; break;
                        case 9U: irOp = IrOp::ShrU; resTy = IrType::Uint32; break;
                        case 10U: irOp = IrOp::ShrS; resTy = IrType::Int32; break;
                        case 11U: irOp = IrOp::BitAnd; resTy = IrType::Uint32; break;
                        case 12U: irOp = IrOp::BitOr;  resTy = IrType::Uint32; break;
                        case 13U: irOp = IrOp::BitXor; resTy = IrType::Uint32; break;
                        default: irOp = IrOp::FAdd; break;
                    }
                    AirVal dst {};
                    dst.lanes = std::max(lhs.lanes, rhs.lanes);
                    dst.type = resTy;
                    for (uint32_t c = 0; c < dst.lanes && c < 4U; ++c) {
                        const uint32_t r0 = (c < lhs.lanes) ? lhs.regs[c] : lhs.regs[0];
                        const uint32_t r1 = (c < rhs.lanes) ? rhs.regs[c] : rhs.regs[0];
                        dst.regs[c] = outIr.emitBinary(irOp, resTy, r0, r1);
                    }
                    fnValues.push_back(dst);
                    ++parsedInstCount;
                } else if (recCode == kFuncCodeCast && ops.size() >= 3U) {
                    const AirVal src = getVal(ops[0]);
                    const uint32_t castOp = static_cast<uint32_t>(ops[2]);
                    AirVal dst = src;
                    IrOp irOp = IrOp::Mov;
                    if (castOp == 5U) { irOp = IrOp::UToF; dst.type = IrType::Float32; }
                    else if (castOp == 6U) { irOp = IrOp::IToF; dst.type = IrType::Float32; }
                    else if (castOp == 3U) { irOp = IrOp::FToU; dst.type = IrType::Uint32; }
                    else if (castOp == 4U) { irOp = IrOp::FToI; dst.type = IrType::Int32; }
                    for (uint32_t c = 0; c < dst.lanes && c < 4U; ++c) {
                        dst.regs[c] = outIr.emitUnary(irOp, dst.type, src.regs[c]);
                    }
                    fnValues.push_back(dst);
                    ++parsedInstCount;
                } else if (recCode == kFuncCodeInsertElem && ops.size() >= 3U) {
                    AirVal vec = getVal(ops[0]);
                    const AirVal elem = getVal(ops[1]);
                    const uint32_t lane = static_cast<uint32_t>(ops[2]) & 3U;
                    vec.lanes = std::max(vec.lanes, lane + 1U);
                    vec.regs[lane] = elem.regs[0];
                    fnValues.push_back(vec);
                    ++parsedInstCount;
                } else if (recCode == kFuncCodeExtractElem && ops.size() >= 2U) {
                    const AirVal vec = getVal(ops[0]);
                    const uint32_t lane = static_cast<uint32_t>(ops[1]) & 3U;
                    AirVal sc {};
                    sc.lanes = 1U;
                    sc.type = vec.type;
                    sc.regs[0] = (lane < vec.lanes) ? vec.regs[lane] : vec.regs[0];
                    fnValues.push_back(sc);
                    ++parsedInstCount;
                } else if (recCode == kFuncCodeInsertVal && ops.size() >= 3U) {
                    AirVal agg = getVal(ops[0]);
                    const AirVal elem = getVal(ops[1]);
                    const uint32_t lane = static_cast<uint32_t>(ops[2]) & 3U;
                    agg.lanes = std::max(agg.lanes, lane + 1U);
                    agg.regs[lane] = elem.regs[0];
                    fnValues.push_back(agg);
                    ++parsedInstCount;
                } else if (recCode == kFuncCodeExtractVal && ops.size() >= 2U) {
                    const AirVal agg = getVal(ops[0]);
                    const uint32_t lane = static_cast<uint32_t>(ops[1]) & 3U;
                    AirVal sc {};
                    sc.lanes = 1U;
                    sc.type = agg.type;
                    sc.regs[0] = (lane < agg.lanes) ? agg.regs[lane] : agg.regs[0];
                    fnValues.push_back(sc);
                    ++parsedInstCount;
                } else if (recCode == kFuncCodeCmp2 && ops.size() >= 3U) {
                    const AirVal lhs = getVal(ops[0]);
                    const AirVal rhs = getVal(ops[1]);
                    const uint32_t pred = static_cast<uint32_t>(ops[2]);
                    IrOp cmpOp = IrOp::CmpLt;
                    if (pred == 1U || pred == 32U) cmpOp = IrOp::CmpEq;
                    else if (pred == 6U || pred == 33U) cmpOp = IrOp::CmpNe;
                    else if (pred == 2U || pred == 34U || pred == 38U) cmpOp = IrOp::CmpGt;
                    else if (pred == 3U || pred == 35U || pred == 39U) cmpOp = IrOp::CmpGe;
                    else if (pred == 5U || pred == 37U || pred == 41U) cmpOp = IrOp::CmpLe;
                    AirVal dst {};
                    dst.lanes = 1U;
                    dst.type = IrType::Bool;
                    dst.regs[0] = outIr.emitBinary(cmpOp, IrType::Float32, lhs.regs[0], rhs.regs[0]);
                    fnValues.push_back(dst);
                    ++parsedInstCount;
                } else if (recCode == kFuncCodeVSelect && ops.size() >= 3U) {
                    const AirVal tv = getVal(ops[0]);
                    const AirVal fv = getVal(ops[1]);
                    const AirVal cv = getVal(ops[2]);
                    AirVal dst {};
                    dst.lanes = std::max(tv.lanes, fv.lanes);
                    dst.type = tv.type;
                    for (uint32_t c = 0; c < dst.lanes && c < 4U; ++c) {
                        dst.regs[c] = outIr.emitSelect(dst.type, cv.regs[0],
                                                       c < tv.lanes ? tv.regs[c] : tv.regs[0],
                                                       c < fv.lanes ? fv.regs[c] : fv.regs[0]);
                    }
                    fnValues.push_back(dst);
                    ++parsedInstCount;
                } else if (recCode == kFuncCodeLoad && ops.size() >= 1U) {
                    const AirVal addr = getVal(ops[0]);
                    IrInst ld {};
                    ld.op = IrOp::LoadBuffer;
                    ld.type = IrType::Float32;
                    ld.dst = outIr.allocVreg();
                    ld.imm0 = 0U;
                    ld.src[0] = addr.regs[0];
                    AirVal dst {};
                    dst.lanes = 1U;
                    dst.regs[0] = outIr.emit(ld);
                    fnValues.push_back(dst);
                    ++parsedInstCount;
                } else if (recCode == kFuncCodeStore && ops.size() >= 2U) {
                    const AirVal addr = getVal(ops[0]);
                    const AirVal val = getVal(ops[1]);
                    IrInst st {};
                    st.op = IrOp::StoreBuffer;
                    st.type = val.type;
                    st.imm0 = 0U;
                    st.src[0] = addr.regs[0];
                    st.src[1] = val.regs[0];
                    outIr.emit(st);
                    ++parsedInstCount;
                } else if (recCode == kFuncCodeCall && ops.size() >= 3U) {
                    // ops[0] = paramAttrs, ops[1] = ccFlags, ops[2] = fnId, ops[3..] = args
                    const uint32_t calleeId = static_cast<uint32_t>(ops[2]);
                    std::string calleeName;
                    auto itSym = valueSymtab.find(calleeId);
                    if (itSym != valueSymtab.end()) {
                        calleeName = itSym->second;
                    }
                    AirVal dst {};
                    if (calleeName.find("sample_texture") != std::string::npos) {
                        const AirVal uv = (ops.size() >= 5U) ? getVal(ops[4]) : getVal(ops[3]);
                        IrInst smp {};
                        smp.op = IrOp::SampleTexture4;
                        smp.type = IrType::Float32;
                        smp.imm0 = 0U;
                        smp.imm1 = 0U;
                        smp.src[0] = uv.regs[0];
                        smp.src[1] = (uv.lanes >= 2U) ? uv.regs[1] : uv.regs[0];
                        smp.dst = outIr.allocVreg();
                        smp.dstExtra[0] = outIr.allocVreg();
                        smp.dstExtra[1] = outIr.allocVreg();
                        smp.dstExtra[2] = outIr.allocVreg();
                        outIr.emit(smp);
                        outIr.findOrAddBinding(IrResourceBinding::Kind::Texture2D, 0U, false);
                        outIr.findOrAddBinding(IrResourceBinding::Kind::Sampler, 0U, false);
                        dst.lanes = 4U;
                        dst.regs[0] = smp.dst;
                        dst.regs[1] = smp.dstExtra[0];
                        dst.regs[2] = smp.dstExtra[1];
                        dst.regs[3] = smp.dstExtra[2];
                    } else if (calleeName.find("sin") != std::string::npos && ops.size() >= 4U) {
                        const AirVal a0 = getVal(ops[3]);
                        dst.lanes = 1U;
                        dst.regs[0] = outIr.emitUnary(IrOp::FSin, IrType::Float32, a0.regs[0]);
                    } else if (calleeName.find("cos") != std::string::npos && ops.size() >= 4U) {
                        const AirVal a0 = getVal(ops[3]);
                        dst.lanes = 1U;
                        dst.regs[0] = outIr.emitUnary(IrOp::FCos, IrType::Float32, a0.regs[0]);
                    } else if (calleeName.find("sqrt") != std::string::npos && ops.size() >= 4U) {
                        const AirVal a0 = getVal(ops[3]);
                        dst.lanes = 1U;
                        dst.regs[0] = outIr.emitUnary(IrOp::FSqrt, IrType::Float32, a0.regs[0]);
                    } else if (calleeName.find("thread_position_in_grid") != std::string::npos) {
                        IrInst tid {};
                        tid.op = IrOp::LoadThreadId;
                        tid.type = IrType::Uint32;
                        tid.dst = outIr.allocVreg();
                        tid.imm0 = 0U;
                        dst.lanes = 1U;
                        dst.type = IrType::Uint32;
                        dst.regs[0] = outIr.emit(tid);
                    } else {
                        dst.lanes = 1U;
                        dst.regs[0] = outIr.emitConstF32(0.0f);
                    }
                    fnValues.push_back(dst);
                    ++parsedInstCount;
                } else if (recCode == kFuncCodeRet) {
                    if (!ops.empty()) {
                        const AirVal rv = getVal(ops[0]);
                        IrInst st {};
                        st.op = (outIr.stage == ShaderStage::Vertex) ? IrOp::StorePosition : IrOp::StoreColor;
                        st.type = IrType::Float32;
                        st.imm0 = 0U;
                        for (uint32_t c = 0; c < 4U; ++c) {
                            st.src[c] = (c < rv.lanes) ? rv.regs[c] : outIr.emitConstF32(c == 3U ? 1.0f : 0.0f);
                        }
                        outIr.emit(st);
                        ++parsedInstCount;
                    }
                }
            }
        }
        return !bs.failed();
    };

    // Top-level bitcode stream uses 2-bit abbreviation IDs
    while (!bs.atEnd() && !bs.failed()) {
        const uint32_t abbrevId = static_cast<uint32_t>(bs.readBits(2U));
        if (bs.failed() || abbrevId != 1U) {
            break;
        }
        const uint32_t blockId = static_cast<uint32_t>(bs.readVbr(8U));
        const uint32_t abbrevWidth = static_cast<uint32_t>(bs.readVbr(4U));
        bs.alignTo32();
        const uint64_t blockLenDwords = bs.readBits(32U);
        const uint64_t blockEndBits = bs.bitPos() + blockLenDwords * 32ULL;

        if (!parseBlock(blockId, abbrevWidth)) {
            break;
        }
        if (bs.bitPos() < blockEndBits) {
            if (!bs.skipBits(blockEndBits - bs.bitPos())) break;
        }
    }

    if (parsedInstCount == 0U) {
        outDiag = "Bitcode stream parsed with zero lowered AIR instructions";
        return false;
    }

    outIr.valid = true;
    optimizeShaderIr(outIr);
    return true;
}

} // namespace

AirParseResult inspectAirPayload(const void *data, size_t length) {
    AirParseResult out {};
    if (!data || length < 8U) {
        out.diagnostic = "Empty or truncated Metal binary payload";
        return out;
    }

    const auto *b = static_cast<const uint8_t *>(data);

    // Unwrap Fat Mach-O universal binary (0xCAFEBABE)
    if (b[0] == 0xCAU && b[1] == 0xFEU && b[2] == 0xBAU && b[3] == 0xBEU) {
        const uint32_t nfat = readBe32(b + 4U);
        if (nfat > 0U && nfat <= 64U && static_cast<size_t>(nfat) * 20U + 8U <= length) {
            for (uint32_t i = 0; i < nfat; ++i) {
                const uint8_t *arch = b + 8U + i * 20U;
                const uint32_t off = readBe32(arch + 8U);
                const uint32_t sz = readBe32(arch + 12U);
                if (off < length && sz >= 8U && static_cast<size_t>(sz) <= length - off) {
                    const uint8_t *slice = b + off;
                    if (slice[0] == 'M' && slice[1] == 'T' && slice[2] == 'L' && slice[3] == 'B') {
                        return inspectAirPayload(slice, sz);
                    }
                }
            }
        }
        out.diagnostic = "Fat binary contained no MTLB slice";
        return out;
    }

    // Raw LLVM Bitcode or Bitcode Wrapper
    if ((b[0] == 0x42U && b[1] == 0x43U && b[2] == 0xC0U && b[3] == 0xDEU) ||
        (length >= 20U && readLe32(b) == 0x0B17C0DEU)) {
        out.isLlvmBitcode = true;
        AirFunctionEntry e {};
        e.name = "main";
        e.bitcodeOffset = 0ULL;
        e.bitcodeSize = length;
        out.functions.push_back(std::move(e));
        return out;
    }

    // Apple Metal Library Container ("MTLB")
    if (b[0] == 'M' && b[1] == 'T' && b[2] == 'L' && b[3] == 'B') {
        out.isMetallib = true;
        out.versionMajor = readLe16(b + 4U);
        out.versionMinor = readLe16(b + 6U);

        // MTLB header (88 bytes):
        //   +24 (u64): function list offset, +32 (u64): function list size
        //   +72 (u64): bitcode section offset, +80 (u64): bitcode section size
        uint64_t bcSectionOff = 0ULL;
        uint64_t bcSectionSize = 0ULL;
        if (length >= 88U) {
            bcSectionOff = readLe64(b + 72U);
            bcSectionSize = readLe64(b + 80U);
            if (bcSectionOff >= length || bcSectionSize > length - bcSectionOff) {
                bcSectionOff = 0ULL;
                bcSectionSize = 0ULL;
            }
        }

        if (length >= 48U) {
            const uint64_t fnOff = readLe64(b + 24U);
            const uint64_t fnSize = readLe64(b + 32U);
            if (fnOff < length && fnSize > 4U && fnSize <= static_cast<uint64_t>(length) - fnOff) {
                const uint8_t *cur = b + fnOff;
                const uint8_t *end = cur + fnSize;
                AirFunctionEntry active {};
                bool hasActive = false;

                while (cur + 6 <= end && out.functions.size() < 256U) {
                    if (std::memcmp(cur, "NAME", 4) == 0) {
                        const uint16_t nameLen = readLe16(cur + 4U);
                        if (nameLen > 1U && cur + 6U + nameLen <= end) {
                            if (hasActive && !active.name.empty()) {
                                out.functions.push_back(active);
                            }
                            active = AirFunctionEntry {};
                            const char *s = reinterpret_cast<const char *>(cur + 6U);
                            size_t slen = 0;
                            while (slen < nameLen && s[slen] != '\0') ++slen;
                            active.name.assign(s, slen);
                            hasActive = !active.name.empty();
                            cur += 6U + nameLen;
                            continue;
                        }
                    } else if (hasActive && std::memcmp(cur, "TYPE", 4) == 0) {
                        const uint16_t tLen = readLe16(cur + 4U);
                        if (tLen >= 1U && cur + 6U + tLen <= end) {
                            const uint8_t kind = cur[6U];
                            if (kind == 0U) active.stage = ShaderStage::Vertex;
                            else if (kind == 1U) active.stage = ShaderStage::Fragment;
                            else if (kind == 2U) active.stage = ShaderStage::Compute;
                            cur += 6U + tLen;
                            continue;
                        }
                    } else if (hasActive && std::memcmp(cur, "OFFT", 4) == 0) {
                        const uint16_t oLen = readLe16(cur + 4U);
                        if (oLen >= 24U && cur + 6U + oLen <= end) {
                            // OFFT stores 3x uint64: [publicMetaOff, privateMetaOff, bitcodeOff]
                            const uint64_t relBcOff = readLe64(cur + 6U + 16U);
                            if (bcSectionOff != 0ULL && relBcOff < bcSectionSize) {
                                active.bitcodeOffset = bcSectionOff + relBcOff;
                                active.bitcodeSize = bcSectionSize - relBcOff;
                            }
                            cur += 6U + oLen;
                            continue;
                        }
                    } else if (hasActive && std::memcmp(cur, "MDSZ", 4) == 0) {
                        const uint16_t sLen = readLe16(cur + 4U);
                        if (sLen >= 8U && cur + 6U + sLen <= end) {
                            const uint64_t bcSz = readLe64(cur + 6U);
                            if (bcSz > 0U && active.bitcodeOffset + bcSz <= length) {
                                active.bitcodeSize = bcSz;
                            }
                            cur += 6U + sLen;
                            continue;
                        }
                    } else if (hasActive && std::memcmp(cur, "ENDT", 4) == 0) {
                        if (!active.name.empty()) {
                            out.functions.push_back(active);
                        }
                        hasActive = false;
                        cur += 4U;
                        continue;
                    }
                    ++cur;
                }
                if (hasActive && !active.name.empty()) {
                    out.functions.push_back(active);
                }
            }
        }

        // If any function lacked an explicit OFFT record, attach the container bitcode section
        if (bcSectionOff != 0ULL && bcSectionSize >= 4U) {
            for (auto &f : out.functions) {
                if (f.bitcodeSize == 0ULL) {
                    f.bitcodeOffset = bcSectionOff;
                    f.bitcodeSize = bcSectionSize;
                }
            }
        }
        return out;
    }

    out.diagnostic = "Unrecognized Metal binary format (neither MTLB nor LLVM bitcode)";
    return out;
}

AirParseResult decodeAirBitcodeToIr(const void *data, size_t length,
                                    const std::string &funcName,
                                    ShaderStage hintStage) {
    AirParseResult res = inspectAirPayload(data, length);
    if (!data || length < 8U) {
        return res;
    }

    const auto *b = static_cast<const uint8_t *>(data);
    uint64_t bcOff = 0ULL;
    uint64_t bcSize = 0ULL;
    ShaderStage stage = hintStage;

    // Select matching function slice if present
    for (const auto &f : res.functions) {
        if (funcName.empty() || f.name == funcName) {
            stage = f.stage;
            bcOff = f.bitcodeOffset;
            bcSize = f.bitcodeSize;
            break;
        }
    }

    // Fallback: scan payload for embedded BC\xc0\xde magic if OFFT was absent
    if (bcSize == 0ULL) {
        for (size_t i = 0; i + 4U <= length; ++i) {
            if (b[i] == 0x42U && b[i + 1U] == 0x43U && b[i + 2U] == 0xC0U && b[i + 3U] == 0xDEU) {
                bcOff = i;
                bcSize = length - i;
                break;
            }
        }
    }

    if (bcSize >= 4U && bcOff < length && bcSize <= static_cast<uint64_t>(length) - bcOff) {
        std::string diag;
        if (parseLlvmBitcodeModule(b + bcOff, static_cast<size_t>(bcSize),
                                   funcName, stage, res.loweredIr, diag)) {
            res.irLowered = true;
            res.isLlvmBitcode = true;
        } else {
            res.diagnostic = diag;
        }
    } else if (res.diagnostic.empty()) {
        res.diagnostic = "No LLVM bitcode slice found inside MTLB container";
    }

    return res;
}

} // namespace IntelXe::Gen12
