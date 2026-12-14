#include "IntelXeMslFrontend.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace IntelXe::Gen12 {

namespace {

enum class TokKind : uint8_t {
    Eof = 0,
    Ident,
    IntLit,
    FloatLit,
    LParen, RParen,
    LBrace, RBrace,
    LBracket, RBracket,
    LAngle, RAngle,
    Comma, Semi, Dot, Colon, Question,
    Plus, Minus, Star, Slash,
    Assign, PlusAssign, MinusAssign, StarAssign, SlashAssign,
    Eq, Ne, Le, Ge,
    Amp, AmpAmp, Pipe, PipePipe, Bang,
    PlusPlus, MinusMinus,
    AttrOpen,  // [[
    AttrClose, // ]]
};

struct Token {
    TokKind kind = TokKind::Eof;
    std::string text;
    double numVal = 0.0;
    int64_t intVal = 0;
};

std::vector<Token> tokenizeMsl(const std::string &src) {
    std::vector<Token> out;
    const size_t n = src.size();
    size_t i = 0;

    while (i < n) {
        const char c = src[i];
        if (std::isspace(static_cast<unsigned char>(c))) {
            ++i;
            continue;
        }
        // Line comment
        if (c == '/' && i + 1 < n && src[i + 1] == '/') {
            i += 2;
            while (i < n && src[i] != '\n') ++i;
            continue;
        }
        // Block comment
        if (c == '/' && i + 1 < n && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) ++i;
            i = std::min(n, i + 2);
            continue;
        }
        // Preprocessor line (#include, #pragma, #define)
        if (c == '#') {
            while (i < n && src[i] != '\n') ++i;
            continue;
        }
        // Identifier / keyword
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            size_t start = i++;
            while (i < n && (std::isalnum(static_cast<unsigned char>(src[i])) || src[i] == '_')) {
                ++i;
            }
            Token t {};
            t.kind = TokKind::Ident;
            t.text = src.substr(start, i - start);
            out.push_back(std::move(t));
            continue;
        }
        // Number literal
        if (std::isdigit(static_cast<unsigned char>(c)) ||
            (c == '.' && i + 1 < n && std::isdigit(static_cast<unsigned char>(src[i + 1])))) {
            size_t start = i;
            bool isFloat = (c == '.');
            if (c == '0' && i + 1 < n && (src[i + 1] == 'x' || src[i + 1] == 'X')) {
                i += 2;
                while (i < n && std::isxdigit(static_cast<unsigned char>(src[i]))) ++i;
            } else {
                while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) ++i;
                if (i < n && src[i] == '.') {
                    isFloat = true;
                    ++i;
                    while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) ++i;
                }
                if (i < n && (src[i] == 'e' || src[i] == 'E')) {
                    isFloat = true;
                    ++i;
                    if (i < n && (src[i] == '+' || src[i] == '-')) ++i;
                    while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) ++i;
                }
            }
            std::string raw = src.substr(start, i - start);
            // Consume trailing type suffix (f, h, u, l)
            while (i < n && (src[i] == 'f' || src[i] == 'F' || src[i] == 'h' ||
                             src[i] == 'H' || src[i] == 'u' || src[i] == 'U' ||
                             src[i] == 'l' || src[i] == 'L')) {
                if (src[i] == 'f' || src[i] == 'F' || src[i] == 'h' || src[i] == 'H') {
                    isFloat = true;
                }
                ++i;
            }
            Token t {};
            t.text = raw;
            if (isFloat) {
                t.kind = TokKind::FloatLit;
                t.numVal = std::strtod(raw.c_str(), nullptr);
            } else {
                t.kind = TokKind::IntLit;
                t.intVal = std::strtoll(raw.c_str(), nullptr, 0);
                t.numVal = static_cast<double>(t.intVal);
            }
            out.push_back(std::move(t));
            continue;
        }

        // Two-character tokens
        auto pushSimple = [&](TokKind k, size_t len) {
            Token t {};
            t.kind = k;
            t.text = src.substr(i, len);
            out.push_back(std::move(t));
            i += len;
        };

        if (i + 1 < n) {
            const char c2 = src[i + 1];
            if (c == '[' && c2 == '[') { pushSimple(TokKind::AttrOpen, 2); continue; }
            if (c == ']' && c2 == ']') { pushSimple(TokKind::AttrClose, 2); continue; }
            if (c == '=' && c2 == '=') { pushSimple(TokKind::Eq, 2); continue; }
            if (c == '!' && c2 == '=') { pushSimple(TokKind::Ne, 2); continue; }
            if (c == '<' && c2 == '=') { pushSimple(TokKind::Le, 2); continue; }
            if (c == '>' && c2 == '=') { pushSimple(TokKind::Ge, 2); continue; }
            if (c == '+' && c2 == '=') { pushSimple(TokKind::PlusAssign, 2); continue; }
            if (c == '-' && c2 == '=') { pushSimple(TokKind::MinusAssign, 2); continue; }
            if (c == '*' && c2 == '=') { pushSimple(TokKind::StarAssign, 2); continue; }
            if (c == '/' && c2 == '=') { pushSimple(TokKind::SlashAssign, 2); continue; }
            if (c == '+' && c2 == '+') { pushSimple(TokKind::PlusPlus, 2); continue; }
            if (c == '-' && c2 == '-') { pushSimple(TokKind::MinusMinus, 2); continue; }
            if (c == '&' && c2 == '&') { pushSimple(TokKind::AmpAmp, 2); continue; }
            if (c == '|' && c2 == '|') { pushSimple(TokKind::PipePipe, 2); continue; }
        }

        switch (c) {
            case '(': pushSimple(TokKind::LParen, 1); break;
            case ')': pushSimple(TokKind::RParen, 1); break;
            case '{': pushSimple(TokKind::LBrace, 1); break;
            case '}': pushSimple(TokKind::RBrace, 1); break;
            case '[': pushSimple(TokKind::LBracket, 1); break;
            case ']': pushSimple(TokKind::RBracket, 1); break;
            case '<': pushSimple(TokKind::LAngle, 1); break;
            case '>': pushSimple(TokKind::RAngle, 1); break;
            case ',': pushSimple(TokKind::Comma, 1); break;
            case ';': pushSimple(TokKind::Semi, 1); break;
            case '.': pushSimple(TokKind::Dot, 1); break;
            case ':': pushSimple(TokKind::Colon, 1); break;
            case '?': pushSimple(TokKind::Question, 1); break;
            case '+': pushSimple(TokKind::Plus, 1); break;
            case '-': pushSimple(TokKind::Minus, 1); break;
            case '*': pushSimple(TokKind::Star, 1); break;
            case '/': pushSimple(TokKind::Slash, 1); break;
            case '=': pushSimple(TokKind::Assign, 1); break;
            case '&': pushSimple(TokKind::Amp, 1); break;
            case '|': pushSimple(TokKind::Pipe, 1); break;
            case '!': pushSimple(TokKind::Bang, 1); break;
            default: ++i; break;
        }
    }

    Token eof {};
    eof.kind = TokKind::Eof;
    out.push_back(eof);
    return out;
}

struct MslTypeInfo {
    std::string name;
    IrType scalar = IrType::Float32;
    uint32_t lanes = 1; // 1..4 for scalar/vec, 16 for float4x4
    bool isTexture = false;
    bool isSampler = false;
    bool isStruct = false;
    bool isPointer = false;
};

struct MslStructField {
    std::string name;
    MslTypeInfo type;
    bool isPosition = false;
    int32_t attrIndex = -1;
    uint32_t dwordOffset = 0;
};

struct MslStructDef {
    std::string name;
    std::vector<MslStructField> fields;
    uint32_t totalDwords = 0;
};

struct MslValue {
    IrType scalar = IrType::Float32;
    uint32_t lanes = 0; // 1..4, or 16 for mat4
    uint32_t regs[16] {};
    bool isStruct = false;
    std::string structName;
    std::unordered_map<std::string, MslValue> fields;

    // Resource tags for buffer/texture/sampler parameters
    bool isBuffer = false;
    bool isTexture = false;
    bool isSampler = false;
    uint32_t bindingIndex = 0;
    bool isUniformStruct = false;
    std::string elemStructName;
    MslTypeInfo elemType {};

    // Compile-time integer tracking for bounded for-loop unrolling
    bool hasConstInt = false;
    int32_t constInt = 0;
};

bool isBuiltinTypeName(const std::string &s, MslTypeInfo &out) {
    out = MslTypeInfo {};
    out.name = s;
    if (s == "float" || s == "half")     { out.scalar = IrType::Float32; out.lanes = 1; return true; }
    if (s == "float2" || s == "half2")   { out.scalar = IrType::Float32; out.lanes = 2; return true; }
    if (s == "float3" || s == "half3")   { out.scalar = IrType::Float32; out.lanes = 3; return true; }
    if (s == "float4" || s == "half4")   { out.scalar = IrType::Float32; out.lanes = 4; return true; }
    if (s == "float4x4" || s == "half4x4") { out.scalar = IrType::Float32; out.lanes = 16; return true; }
    if (s == "int")                      { out.scalar = IrType::Int32;   out.lanes = 1; return true; }
    if (s == "int2")                     { out.scalar = IrType::Int32;   out.lanes = 2; return true; }
    if (s == "int3")                     { out.scalar = IrType::Int32;   out.lanes = 3; return true; }
    if (s == "int4")                     { out.scalar = IrType::Int32;   out.lanes = 4; return true; }
    if (s == "uint")                     { out.scalar = IrType::Uint32;  out.lanes = 1; return true; }
    if (s == "uint2")                    { out.scalar = IrType::Uint32;  out.lanes = 2; return true; }
    if (s == "uint3")                    { out.scalar = IrType::Uint32;  out.lanes = 3; return true; }
    if (s == "uint4")                    { out.scalar = IrType::Uint32;  out.lanes = 4; return true; }
    if (s == "bool")                     { out.scalar = IrType::Bool;    out.lanes = 1; return true; }
    if (s == "void")                     { out.scalar = IrType::Void;    out.lanes = 0; return true; }
    if (s == "texture2d")                { out.isTexture = true; return true; }
    if (s == "sampler")                  { out.isSampler = true; return true; }
    return false;
}

bool isQualifier(const std::string &s) {
    return s == "const" || s == "constant" || s == "device" || s == "thread" ||
           s == "threadgroup" || s == "packed_float3" || s == "inline" || s == "static";
}

class MslParser {
public:
    explicit MslParser(const std::vector<Token> &toks) : fToks(toks) {}

    std::vector<MslEntryPointInfo> scanEntryPoints() {
        std::vector<MslEntryPointInfo> list;
        fPos = 0;
        while (!atEnd()) {
            if (peek().kind == TokKind::Ident &&
                (peek().text == "vertex" || peek().text == "fragment" || peek().text == "kernel")) {
                ShaderStage st = ShaderStage::Fragment;
                if (peek().text == "vertex") st = ShaderStage::Vertex;
                else if (peek().text == "kernel") st = ShaderStage::Compute;
                advance();
                // Skip return type + optional template args + qualifiers
                skipTypeSpec();
                if (peek().kind == TokKind::Ident) {
                    std::string fnName = advance().text;
                    if (peek().kind == TokKind::LParen) {
                        list.push_back({fnName, st});
                    }
                }
            } else if (peek().kind == TokKind::LBrace) {
                skipBalancedBrace();
            } else {
                advance();
            }
        }
        return list;
    }

    IrFunction compile(const std::string &targetEntry) {
        fFn = IrFunction {};
        fPos = 0;
        fStructs.clear();
        fVars.clear();

        // First pass: collect top-level struct definitions and locate the target function
        size_t fnStartPos = SIZE_MAX;
        ShaderStage foundStage = ShaderStage::Fragment;
        std::string foundName;

        while (!atEnd()) {
            if (peek().kind == TokKind::Ident && peek().text == "struct") {
                parseStructDef();
                continue;
            }
            if (peek().kind == TokKind::Ident &&
                (peek().text == "vertex" || peek().text == "fragment" || peek().text == "kernel")) {
                const size_t save = fPos;
                ShaderStage st = ShaderStage::Fragment;
                if (peek().text == "vertex") st = ShaderStage::Vertex;
                else if (peek().text == "kernel") st = ShaderStage::Compute;
                advance();
                skipTypeSpec();
                if (peek().kind == TokKind::Ident) {
                    const std::string name = peek().text;
                    if (targetEntry.empty() || name == targetEntry) {
                        fnStartPos = save;
                        foundStage = st;
                        foundName = name;
                        break;
                    }
                }
                while (!atEnd() && peek().kind != TokKind::LBrace && peek().kind != TokKind::Semi) {
                    advance();
                }
                if (peek().kind == TokKind::LBrace) {
                    skipBalancedBrace();
                }
                continue;
            }
            if (peek().kind == TokKind::LBrace) {
                skipBalancedBrace();
            } else {
                advance();
            }
        }

        if (fnStartPos == SIZE_MAX) {
            fFn.error = "MSL entry point not found: " + targetEntry;
            return fFn;
        }

        fPos = fnStartPos;
        fFn.name = foundName;
        fFn.stage = foundStage;
        advance(); // vertex / fragment / kernel
        fRetType = parseTypeSpec();
        advance(); // function name

        if (!expect(TokKind::LParen)) {
            fFn.error = "Expected '(' in function signature";
            return fFn;
        }
        parseParameters();
        if (!expect(TokKind::RParen)) {
            fFn.error = "Expected ')' after function parameters";
            return fFn;
        }
        // Optional trailing function attributes
        while (peek().kind == TokKind::AttrOpen) {
            skipAttribute();
        }
        if (!expect(TokKind::LBrace)) {
            fFn.error = "Expected '{' starting function body";
            return fFn;
        }
        parseBlockStatements();
        if (fFn.error.empty()) {
            fFn.valid = true;
            optimizeShaderIr(fFn);
        }
        return fFn;
    }

private:
    const std::vector<Token> &fToks;
    size_t fPos = 0;
    IrFunction fFn {};
    MslTypeInfo fRetType {};
    std::unordered_map<std::string, MslStructDef> fStructs;
    std::unordered_map<std::string, MslValue> fVars;

    const Token &peek(size_t ahead = 0) const {
        const size_t idx = fPos + ahead;
        return (idx < fToks.size()) ? fToks[idx] : fToks.back();
    }
    const Token &advance() {
        const Token &t = peek();
        if (fPos + 1 < fToks.size()) ++fPos;
        return t;
    }
    bool atEnd() const { return peek().kind == TokKind::Eof; }
    bool match(TokKind k) {
        if (peek().kind == k) { advance(); return true; }
        return false;
    }
    bool expect(TokKind k) {
        if (peek().kind == k) { advance(); return true; }
        return false;
    }

    void skipBalancedBrace() {
        if (!match(TokKind::LBrace)) return;
        int depth = 1;
        while (!atEnd() && depth > 0) {
            if (peek().kind == TokKind::LBrace) ++depth;
            else if (peek().kind == TokKind::RBrace) --depth;
            advance();
        }
    }

    struct ParsedAttr {
        std::string name;
        int32_t index = -1;
    };

    ParsedAttr parseAttribute() {
        ParsedAttr attr {};
        if (!match(TokKind::AttrOpen)) return attr;
        if (peek().kind == TokKind::Ident) {
            attr.name = advance().text;
            if (match(TokKind::LParen)) {
                if (peek().kind == TokKind::IntLit) {
                    attr.index = static_cast<int32_t>(advance().intVal);
                }
                match(TokKind::RParen);
            }
        }
        while (!atEnd() && peek().kind != TokKind::AttrClose) advance();
        match(TokKind::AttrClose);
        return attr;
    }

    void skipAttribute() { (void)parseAttribute(); }

    void skipTypeSpec() {
        while (!atEnd() && peek().kind == TokKind::Ident && isQualifier(peek().text)) advance();
        if (peek().kind == TokKind::Ident) advance();
        if (peek().kind == TokKind::LAngle) {
            int depth = 1;
            advance();
            while (!atEnd() && depth > 0) {
                if (peek().kind == TokKind::LAngle) ++depth;
                else if (peek().kind == TokKind::RAngle) --depth;
                advance();
            }
        }
        while (peek().kind == TokKind::Star || peek().kind == TokKind::Amp ||
               (peek().kind == TokKind::Ident && isQualifier(peek().text))) {
            advance();
        }
    }

    MslTypeInfo parseTypeSpec() {
        MslTypeInfo ti {};
        while (!atEnd() && peek().kind == TokKind::Ident && isQualifier(peek().text)) {
            advance();
        }
        if (peek().kind == TokKind::Ident) {
            const std::string tname = advance().text;
            if (!isBuiltinTypeName(tname, ti)) {
                ti.name = tname;
                if (fStructs.count(tname)) {
                    ti.isStruct = true;
                }
            }
        }
        // Optional template arguments (e.g., texture2d<float, access::sample>)
        if (match(TokKind::LAngle)) {
            int depth = 1;
            while (!atEnd() && depth > 0) {
                if (peek().kind == TokKind::LAngle) ++depth;
                else if (peek().kind == TokKind::RAngle) --depth;
                advance();
            }
        }
        while (peek().kind == TokKind::Star || peek().kind == TokKind::Amp ||
               (peek().kind == TokKind::Ident && isQualifier(peek().text))) {
            if (peek().kind == TokKind::Star || peek().kind == TokKind::Amp) {
                ti.isPointer = true;
            }
            advance();
        }
        return ti;
    }

    void parseStructDef() {
        advance(); // 'struct'
        if (peek().kind != TokKind::Ident) return;
        MslStructDef def {};
        def.name = advance().text;
        if (!match(TokKind::LBrace)) return;
        uint32_t offsetDwords = 0;
        while (!atEnd() && peek().kind != TokKind::RBrace) {
            MslTypeInfo ft = parseTypeSpec();
            if (peek().kind != TokKind::Ident) {
                while (!atEnd() && peek().kind != TokKind::Semi && peek().kind != TokKind::RBrace) advance();
                match(TokKind::Semi);
                continue;
            }
            MslStructField field {};
            field.type = ft;
            field.name = advance().text;
            field.dwordOffset = offsetDwords;
            while (peek().kind == TokKind::AttrOpen) {
                ParsedAttr a = parseAttribute();
                if (a.name == "position") field.isPosition = true;
                if (a.name == "attribute") field.attrIndex = a.index;
            }
            offsetDwords += std::max(1U, ft.lanes);
            def.fields.push_back(std::move(field));
            match(TokKind::Semi);
        }
        def.totalDwords = offsetDwords;
        match(TokKind::RBrace);
        match(TokKind::Semi);
        fStructs[def.name] = std::move(def);
    }

    MslValue makeScalarF32(uint32_t reg) {
        MslValue v {};
        v.scalar = IrType::Float32;
        v.lanes = 1;
        v.regs[0] = reg;
        return v;
    }

    MslValue makeConstF32(float val) {
        return makeScalarF32(fFn.emitConstF32(val));
    }

    MslValue makeConstInt(int32_t val, IrType ty = IrType::Int32) {
        MslValue v {};
        v.scalar = ty;
        v.lanes = 1;
        v.regs[0] = (ty == IrType::Uint32)
                  ? fFn.emitConstU32(static_cast<uint32_t>(val))
                  : fFn.emitConstI32(val);
        v.hasConstInt = true;
        v.constInt = val;
        return v;
    }

    uint32_t ensureFloatReg(uint32_t reg, IrType fromTy) {
        if (fromTy == IrType::Float32) return reg;
        if (fromTy == IrType::Int32) return fFn.emitUnary(IrOp::IToF, IrType::Float32, reg);
        return fFn.emitUnary(IrOp::UToF, IrType::Float32, reg);
    }

    void parseParameters() {
        while (!atEnd() && peek().kind != TokKind::RParen) {
            bool isDeviceWrite = false;
            size_t scan = fPos;
            while (scan < fToks.size() && fToks[scan].kind == TokKind::Ident && isQualifier(fToks[scan].text)) {
                if (fToks[scan].text == "device") isDeviceWrite = true;
                if (fToks[scan].text == "const" || fToks[scan].text == "constant") isDeviceWrite = false;
                ++scan;
            }

            MslTypeInfo pt = parseTypeSpec();
            std::string pname;
            if (peek().kind == TokKind::Ident) {
                pname = advance().text;
            }
            ParsedAttr attr {};
            while (peek().kind == TokKind::AttrOpen) {
                attr = parseAttribute();
            }

            MslValue val {};
            if (pt.isTexture || attr.name == "texture") {
                val.isTexture = true;
                val.bindingIndex = (attr.index >= 0) ? static_cast<uint32_t>(attr.index) : 0U;
                fFn.findOrAddBinding(IrResourceBinding::Kind::Texture2D, val.bindingIndex, false);
            } else if (pt.isSampler || attr.name == "sampler") {
                val.isSampler = true;
                val.bindingIndex = (attr.index >= 0) ? static_cast<uint32_t>(attr.index) : 0U;
                fFn.findOrAddBinding(IrResourceBinding::Kind::Sampler, val.bindingIndex, false);
            } else if (attr.name == "stage_in" && pt.isStruct && fStructs.count(pt.name)) {
                val.isStruct = true;
                val.structName = pt.name;
                const auto &sd = fStructs[pt.name];
                uint32_t autoIdx = 0U;
                for (const auto &field : sd.fields) {
                    MslValue fv {};
                    fv.scalar = field.type.scalar;
                    fv.lanes = std::min(4U, std::max(1U, field.type.lanes));
                    if (fFn.stage == ShaderStage::Vertex) {
                        const uint32_t attrIdx = (field.attrIndex >= 0)
                                               ? static_cast<uint32_t>(field.attrIndex) : autoIdx;
                        fFn.vertexInputCount = std::max(fFn.vertexInputCount, attrIdx + 1U);
                        for (uint32_t c = 0; c < fv.lanes; ++c) {
                            IrInst ld {};
                            ld.op = IrOp::LoadVertexInput;
                            ld.type = IrType::Float32;
                            ld.dst = fFn.allocVreg();
                            ld.imm0 = attrIdx;
                            ld.imm1 = c;
                            fv.regs[c] = fFn.emit(ld);
                        }
                        ++autoIdx;
                    } else {
                        if (field.isPosition) {
                            for (uint32_t c = 0; c < fv.lanes; ++c) {
                                fv.regs[c] = fFn.emitConstF32(c == 3U ? 1.0f : 0.0f);
                            }
                        } else {
                            const uint32_t varIdx = autoIdx++;
                            fFn.varyingCount = std::max(fFn.varyingCount, varIdx + 1U);
                            for (uint32_t c = 0; c < fv.lanes; ++c) {
                                IrInst ld {};
                                ld.op = IrOp::LoadStageIn;
                                ld.type = IrType::Float32;
                                ld.dst = fFn.allocVreg();
                                ld.imm0 = varIdx;
                                ld.imm1 = c;
                                fv.regs[c] = fFn.emit(ld);
                            }
                        }
                    }
                    val.fields[field.name] = std::move(fv);
                }
            } else if (attr.name == "thread_position_in_grid") {
                val.scalar = IrType::Uint32;
                val.lanes = std::min(3U, std::max(1U, pt.lanes));
                for (uint32_t axis = 0; axis < val.lanes; ++axis) {
                    IrInst ld {};
                    ld.op = IrOp::LoadThreadId;
                    ld.type = IrType::Uint32;
                    ld.dst = fFn.allocVreg();
                    ld.imm0 = axis;
                    val.regs[axis] = fFn.emit(ld);
                }
            } else if (attr.name == "vertex_id" || attr.name == "instance_id") {
                val.scalar = IrType::Uint32;
                val.lanes = 1;
                IrInst ld {};
                ld.op = IrOp::LoadThreadId;
                ld.type = IrType::Uint32;
                ld.dst = fFn.allocVreg();
                ld.imm0 = 0U;
                val.regs[0] = fFn.emit(ld);
            } else if (attr.name == "buffer" || pt.isPointer) {
                const uint32_t bIdx = (attr.index >= 0) ? static_cast<uint32_t>(attr.index) : 0U;
                fFn.findOrAddBinding(IrResourceBinding::Kind::Buffer, bIdx, isDeviceWrite);
                val.isBuffer = true;
                val.bindingIndex = bIdx;
                val.elemType = pt;
                if (pt.isStruct && fStructs.count(pt.name)) {
                    val.isUniformStruct = true;
                    val.elemStructName = pt.name;
                    val.isStruct = true;
                    val.structName = pt.name;
                    const auto &sd = fStructs[pt.name];
                    fFn.pushConstantDwords = std::max(fFn.pushConstantDwords, sd.totalDwords);
                    for (const auto &field : sd.fields) {
                        MslValue fv {};
                        fv.scalar = field.type.scalar;
                        fv.lanes = std::min(16U, std::max(1U, field.type.lanes));
                        for (uint32_t c = 0; c < fv.lanes; ++c) {
                            IrInst ld {};
                            ld.op = IrOp::LoadUniform;
                            ld.type = field.type.scalar;
                            ld.dst = fFn.allocVreg();
                            ld.imm0 = bIdx;
                            ld.imm1 = field.dwordOffset + c;
                            fv.regs[c] = fFn.emit(ld);
                        }
                        val.fields[field.name] = std::move(fv);
                    }
                }
            }

            if (!pname.empty()) {
                fVars[pname] = std::move(val);
            }
            if (!match(TokKind::Comma)) {
                break;
            }
        }
    }

    void parseBlockStatements() {
        while (!atEnd() && peek().kind != TokKind::RBrace) {
            parseStatement();
        }
        match(TokKind::RBrace);
    }

    void parseStatement() {
        if (peek().kind == TokKind::Semi) {
            advance();
            return;
        }
        if (peek().kind == TokKind::LBrace) {
            advance();
            parseBlockStatements();
            return;
        }
        if (peek().kind == TokKind::Ident && peek().text == "return") {
            advance();
            if (peek().kind != TokKind::Semi) {
                MslValue rv = parseExpression();
                emitReturnValue(rv);
            }
            match(TokKind::Semi);
            return;
        }
        if (peek().kind == TokKind::Ident && peek().text == "if") {
            parseIfStatement();
            return;
        }
        if (peek().kind == TokKind::Ident && peek().text == "for") {
            parseForStatement();
            return;
        }

        // Variable declaration: Type name [= expr];
        if (isStartOfTypeDecl()) {
            MslTypeInfo dt = parseTypeSpec();
            if (peek().kind == TokKind::Ident) {
                std::string vname = advance().text;
                MslValue val {};
                if (dt.isStruct && fStructs.count(dt.name)) {
                    val.isStruct = true;
                    val.structName = dt.name;
                    for (const auto &fld : fStructs[dt.name].fields) {
                        MslValue fv {};
                        fv.scalar = fld.type.scalar;
                        fv.lanes = std::min(4U, std::max(1U, fld.type.lanes));
                        for (uint32_t c = 0; c < fv.lanes; ++c) {
                            fv.regs[c] = fFn.emitConstF32(0.0f);
                        }
                        val.fields[fld.name] = std::move(fv);
                    }
                } else {
                    val.scalar = dt.scalar;
                    val.lanes = std::min(16U, std::max(1U, dt.lanes));
                    for (uint32_t c = 0; c < val.lanes; ++c) {
                        val.regs[c] = (dt.scalar == IrType::Float32)
                                    ? fFn.emitConstF32(0.0f) : fFn.emitConstU32(0U);
                    }
                }
                if (match(TokKind::Assign)) {
                    MslValue init = parseExpression();
                    val = coerceValue(init, dt);
                }
                fVars[vname] = std::move(val);
            }
            match(TokKind::Semi);
            return;
        }

        // Assignment or expression statement
        parseAssignmentOrExpr();
        match(TokKind::Semi);
    }

    bool isStartOfTypeDecl() const {
        if (peek().kind != TokKind::Ident) return false;
        size_t idx = fPos;
        while (idx < fToks.size() && fToks[idx].kind == TokKind::Ident && isQualifier(fToks[idx].text)) {
            ++idx;
        }
        if (idx >= fToks.size() || fToks[idx].kind != TokKind::Ident) return false;
        MslTypeInfo dummy {};
        const bool isType = isBuiltinTypeName(fToks[idx].text, dummy) || fStructs.count(fToks[idx].text) > 0;
        if (!isType) return false;
        // Distinguish `float4(1,2,3,4)` constructor expression from `float4 x = ...;` declaration
        return (idx + 1 < fToks.size() && fToks[idx + 1].kind == TokKind::Ident);
    }

    void parseIfStatement() {
        advance(); // 'if'
        expect(TokKind::LParen);
        MslValue cond = parseExpression();
        expect(TokKind::RParen);

        const auto beforeVars = fVars;
        parseStatement();
        const auto thenVars = fVars;

        std::unordered_map<std::string, MslValue> elseVars = beforeVars;
        if (peek().kind == TokKind::Ident && peek().text == "else") {
            advance();
            fVars = beforeVars;
            parseStatement();
            elseVars = fVars;
        }

        // Merge modified scalar/vector variables with SSA IrOp::Select (predicated execution)
        const uint32_t condReg = cond.lanes > 0 ? cond.regs[0] : fFn.emitConstU32(1U);
        fVars = beforeVars;
        for (const auto &kv : thenVars) {
            auto itElse = elseVars.find(kv.first);
            if (itElse == elseVars.end()) {
                fVars[kv.first] = kv.second;
                continue;
            }
            const MslValue &tv = kv.second;
            const MslValue &ev = itElse->second;
            if (!tv.isStruct && tv.lanes > 0 && tv.lanes == ev.lanes && tv.lanes <= 4U) {
                MslValue merged = tv;
                merged.hasConstInt = false;
                bool changed = false;
                for (uint32_t c = 0; c < tv.lanes; ++c) {
                    if (tv.regs[c] != ev.regs[c]) {
                        merged.regs[c] = fFn.emitSelect(tv.scalar, condReg, tv.regs[c], ev.regs[c]);
                        changed = true;
                    }
                }
                fVars[kv.first] = changed ? merged : tv;
            } else {
                fVars[kv.first] = tv;
            }
        }
    }

    void parseForStatement() {
        advance(); // 'for'
        expect(TokKind::LParen);
        std::string iterName;
        int32_t startVal = 0;
        int32_t endVal = 0;
        int32_t stepVal = 1;
        bool canUnroll = false;

        if (isStartOfTypeDecl()) {
            parseTypeSpec();
            if (peek().kind == TokKind::Ident) {
                iterName = advance().text;
                if (match(TokKind::Assign)) {
                    MslValue iv = parseExpression();
                    if (iv.hasConstInt) startVal = iv.constInt;
                }
            }
        }
        match(TokKind::Semi);

        // Condition: iter < N or iter <= N
        bool inclusive = false;
        if (peek().kind == TokKind::Ident && peek().text == iterName) {
            advance();
            if (match(TokKind::LAngle) || (inclusive = match(TokKind::Le))) {
                MslValue bv = parseExpression();
                if (bv.hasConstInt) {
                    endVal = inclusive ? (bv.constInt + 1) : bv.constInt;
                    canUnroll = true;
                }
            }
        }
        while (!atEnd() && peek().kind != TokKind::Semi) advance();
        match(TokKind::Semi);

        // Increment: i++ / ++i / i += K
        if (peek().kind == TokKind::PlusPlus) { advance(); if (peek().kind == TokKind::Ident) advance(); stepVal = 1; }
        else if (peek().kind == TokKind::Ident) {
            advance();
            if (match(TokKind::PlusPlus)) stepVal = 1;
            else if (match(TokKind::PlusAssign)) {
                MslValue sv = parseExpression();
                if (sv.hasConstInt && sv.constInt > 0) stepVal = sv.constInt;
            }
        }
        while (!atEnd() && peek().kind != TokKind::RParen) advance();
        match(TokKind::RParen);

        const size_t bodyPos = fPos;
        if (canUnroll && stepVal > 0 && endVal > startVal && ((endVal - startVal) / stepVal) <= 64) {
            for (int32_t cur = startVal; cur < endVal; cur += stepVal) {
                fVars[iterName] = makeConstInt(cur, IrType::Int32);
                fPos = bodyPos;
                parseStatement();
            }
        } else {
            // Single-iteration fallback so shader still compiles cleanly
            if (!iterName.empty()) {
                fVars[iterName] = makeConstInt(startVal, IrType::Int32);
            }
            parseStatement();
        }
    }

    void parseAssignmentOrExpr() {
        if (peek().kind == TokKind::Ident && fVars.count(peek().text)) {
            const std::string lhsName = peek().text;
            // Buffer element store: buf[idx] = expr
            if (fVars[lhsName].isBuffer && peek(1).kind == TokKind::LBracket) {
                advance(); // name
                advance(); // '['
                MslValue idxVal = parseExpression();
                expect(TokKind::RBracket);
                if (match(TokKind::Assign)) {
                    MslValue rhs = parseExpression();
                    const uint32_t bIdx = fVars[lhsName].bindingIndex;
                    fFn.findOrAddBinding(IrResourceBinding::Kind::Buffer, bIdx, true);
                    const uint32_t lanes = std::min(4U, std::max(1U, rhs.lanes));
                    for (uint32_t c = 0; c < lanes; ++c) {
                        uint32_t elemIdxReg = idxVal.regs[0];
                        if (lanes > 1U) {
                            uint32_t stride = fFn.emitConstU32(lanes);
                            uint32_t base = fFn.emitBinary(IrOp::IMul, IrType::Uint32, idxVal.regs[0], stride);
                            uint32_t off = fFn.emitConstU32(c);
                            elemIdxReg = fFn.emitBinary(IrOp::IAdd, IrType::Uint32, base, off);
                        }
                        IrInst st {};
                        st.op = IrOp::StoreBuffer;
                        st.type = rhs.scalar;
                        st.imm0 = bIdx;
                        st.src[0] = elemIdxReg;
                        st.src[1] = rhs.regs[c];
                        fFn.emit(st);
                    }
                    return;
                }
            }
            // Struct member assignment: out.pos = expr
            if (fVars[lhsName].isStruct && peek(1).kind == TokKind::Dot && peek(2).kind == TokKind::Ident) {
                const TokKind opAfter = peek(3).kind;
                if (opAfter == TokKind::Assign || opAfter == TokKind::PlusAssign ||
                    opAfter == TokKind::MinusAssign || opAfter == TokKind::StarAssign ||
                    opAfter == TokKind::SlashAssign) {
                    advance(); // name
                    advance(); // '.'
                    const std::string field = advance().text;
                    const TokKind op = advance().kind;
                    MslValue rhs = parseExpression();
                    if (op == TokKind::Assign) {
                        fVars[lhsName].fields[field] = rhs;
                    } else {
                        fVars[lhsName].fields[field] = applyBinaryOp(op, fVars[lhsName].fields[field], rhs);
                    }
                    return;
                }
            }
            // Plain variable assignment: x = expr / x += expr
            const TokKind nextK = peek(1).kind;
            if (nextK == TokKind::Assign || nextK == TokKind::PlusAssign ||
                nextK == TokKind::MinusAssign || nextK == TokKind::StarAssign ||
                nextK == TokKind::SlashAssign) {
                advance();
                const TokKind op = advance().kind;
                MslValue rhs = parseExpression();
                if (op == TokKind::Assign) {
                    fVars[lhsName] = rhs;
                } else {
                    fVars[lhsName] = applyBinaryOp(op, fVars[lhsName], rhs);
                }
                return;
            }
        }
        (void)parseExpression();
    }

    MslValue coerceValue(const MslValue &v, const MslTypeInfo &dt) {
        if (dt.isStruct || v.isStruct || dt.lanes == 0 || v.lanes == dt.lanes) {
            return v;
        }
        MslValue out {};
        out.scalar = dt.scalar;
        out.lanes = std::min(16U, dt.lanes);
        for (uint32_t c = 0; c < out.lanes; ++c) {
            uint32_t r = (c < v.lanes) ? v.regs[c] : (v.lanes > 0 ? v.regs[0] : fFn.emitConstF32(0.0f));
            if (dt.scalar == IrType::Float32 && v.scalar != IrType::Float32) {
                r = ensureFloatReg(r, v.scalar);
            }
            out.regs[c] = r;
        }
        return out;
    }

    void emitReturnValue(const MslValue &rv) {
        if (fFn.stage == ShaderStage::Fragment) {
            IrInst st {};
            st.op = IrOp::StoreColor;
            st.type = IrType::Float32;
            st.imm0 = 0U;
            for (uint32_t c = 0; c < 4U; ++c) {
                if (c < rv.lanes) {
                    st.src[c] = ensureFloatReg(rv.regs[c], rv.scalar);
                } else {
                    st.src[c] = fFn.emitConstF32(c == 3U ? 1.0f : 0.0f);
                }
            }
            fFn.emit(st);
        } else if (fFn.stage == ShaderStage::Vertex) {
            if (rv.isStruct && fStructs.count(rv.structName)) {
                uint32_t varIdx = 0U;
                for (const auto &fld : fStructs[rv.structName].fields) {
                    auto it = rv.fields.find(fld.name);
                    MslValue fv = (it != rv.fields.end()) ? it->second : MslValue {};
                    IrInst st {};
                    st.op = fld.isPosition ? IrOp::StorePosition : IrOp::StoreVarying;
                    st.type = IrType::Float32;
                    st.imm0 = fld.isPosition ? 0U : varIdx++;
                    for (uint32_t c = 0; c < 4U; ++c) {
                        st.src[c] = (c < fv.lanes)
                                  ? ensureFloatReg(fv.regs[c], fv.scalar)
                                  : fFn.emitConstF32((fld.isPosition && c == 3U) ? 1.0f : 0.0f);
                    }
                    fFn.emit(st);
                }
                fFn.varyingCount = std::max(fFn.varyingCount, varIdx);
            } else {
                IrInst st {};
                st.op = IrOp::StorePosition;
                st.type = IrType::Float32;
                for (uint32_t c = 0; c < 4U; ++c) {
                    st.src[c] = (c < rv.lanes)
                              ? ensureFloatReg(rv.regs[c], rv.scalar)
                              : fFn.emitConstF32(c == 3U ? 1.0f : 0.0f);
                }
                fFn.emit(st);
            }
        }
    }

    MslValue parseExpression() { return parseTernary(); }

    MslValue parseTernary() {
        MslValue c = parseCompare();
        if (match(TokKind::Question)) {
            MslValue tVal = parseExpression();
            expect(TokKind::Colon);
            MslValue fVal = parseTernary();
            const uint32_t lanes = std::max(tVal.lanes, fVal.lanes);
            MslValue out {};
            out.scalar = tVal.scalar;
            out.lanes = std::min(4U, std::max(1U, lanes));
            for (uint32_t i = 0; i < out.lanes; ++i) {
                const uint32_t tr = (i < tVal.lanes) ? tVal.regs[i] : tVal.regs[0];
                const uint32_t fr = (i < fVal.lanes) ? fVal.regs[i] : fVal.regs[0];
                out.regs[i] = fFn.emitSelect(out.scalar, c.regs[0], tr, fr);
            }
            return out;
        }
        return c;
    }

    MslValue parseCompare() {
        MslValue lhs = parseAdd();
        while (peek().kind == TokKind::LAngle || peek().kind == TokKind::RAngle ||
               peek().kind == TokKind::Le || peek().kind == TokKind::Ge ||
               peek().kind == TokKind::Eq || peek().kind == TokKind::Ne) {
            const TokKind op = advance().kind;
            MslValue rhs = parseAdd();
            IrOp iop = IrOp::CmpEq;
            switch (op) {
                case TokKind::LAngle: iop = IrOp::CmpLt; break;
                case TokKind::Le:     iop = IrOp::CmpLe; break;
                case TokKind::RAngle: iop = IrOp::CmpGt; break;
                case TokKind::Ge:     iop = IrOp::CmpGe; break;
                case TokKind::Eq:     iop = IrOp::CmpEq; break;
                case TokKind::Ne:     iop = IrOp::CmpNe; break;
                default: break;
            }
            MslValue out {};
            out.scalar = IrType::Bool;
            out.lanes = 1;
            const IrType cmpTy = (lhs.scalar == IrType::Float32 || rhs.scalar == IrType::Float32)
                               ? IrType::Float32 : lhs.scalar;
            const uint32_t r0 = (cmpTy == IrType::Float32) ? ensureFloatReg(lhs.regs[0], lhs.scalar) : lhs.regs[0];
            const uint32_t r1 = (cmpTy == IrType::Float32) ? ensureFloatReg(rhs.regs[0], rhs.scalar) : rhs.regs[0];
            out.regs[0] = fFn.emitBinary(iop, cmpTy, r0, r1);
            lhs = out;
        }
        return lhs;
    }

    MslValue parseAdd() {
        MslValue lhs = parseMul();
        while (peek().kind == TokKind::Plus || peek().kind == TokKind::Minus) {
            const TokKind op = advance().kind;
            MslValue rhs = parseMul();
            lhs = applyBinaryOp(op, lhs, rhs);
        }
        return lhs;
    }

    MslValue parseMul() {
        MslValue lhs = parseUnary();
        while (peek().kind == TokKind::Star || peek().kind == TokKind::Slash) {
            const TokKind op = advance().kind;
            MslValue rhs = parseUnary();
            lhs = applyBinaryOp(op, lhs, rhs);
        }
        return lhs;
    }

    MslValue applyBinaryOp(TokKind op, const MslValue &a, const MslValue &b) {
        // Handle float4x4 * float4 matrix-vector multiplication!
        if (op == TokKind::Star && a.lanes == 16U && b.lanes == 4U) {
            MslValue out {};
            out.scalar = IrType::Float32;
            out.lanes = 4U;
            // Column-major MSL float4x4: col c has elements regs[c*4 + row]
            for (uint32_t row = 0; row < 4U; ++row) {
                uint32_t acc = fFn.emitBinary(IrOp::FMul, IrType::Float32, a.regs[0U * 4U + row], b.regs[0]);
                for (uint32_t col = 1U; col < 4U; ++col) {
                    uint32_t prod = fFn.emitBinary(IrOp::FMul, IrType::Float32, a.regs[col * 4U + row], b.regs[col]);
                    acc = fFn.emitBinary(IrOp::FAdd, IrType::Float32, acc, prod);
                }
                out.regs[row] = acc;
            }
            return out;
        }

        const bool isFloat = (a.scalar == IrType::Float32 || b.scalar == IrType::Float32);
        const uint32_t lanes = std::min(4U, std::max(1U, std::max(a.lanes, b.lanes)));
        MslValue out {};
        out.scalar = isFloat ? IrType::Float32 : a.scalar;
        out.lanes = lanes;

        IrOp iop = IrOp::FAdd;
        switch (op) {
            case TokKind::Plus:
            case TokKind::PlusAssign:  iop = isFloat ? IrOp::FAdd : IrOp::IAdd; break;
            case TokKind::Minus:
            case TokKind::MinusAssign: iop = isFloat ? IrOp::FSub : IrOp::ISub; break;
            case TokKind::Star:
            case TokKind::StarAssign:  iop = isFloat ? IrOp::FMul : IrOp::IMul; break;
            case TokKind::Slash:
            case TokKind::SlashAssign: iop = IrOp::FDiv; break;
            default: break;
        }

        for (uint32_t c = 0; c < lanes; ++c) {
            uint32_t ra = (c < a.lanes) ? a.regs[c] : a.regs[0];
            uint32_t rb = (c < b.lanes) ? b.regs[c] : b.regs[0];
            if (isFloat) {
                ra = ensureFloatReg(ra, a.scalar);
                rb = ensureFloatReg(rb, b.scalar);
            }
            out.regs[c] = fFn.emitBinary(iop, out.scalar, ra, rb);
        }
        return out;
    }

    MslValue parseUnary() {
        if (match(TokKind::Minus)) {
            MslValue v = parseUnary();
            if (v.hasConstInt) {
                return makeConstInt(-v.constInt, v.scalar);
            }
            MslValue out = v;
            out.hasConstInt = false;
            for (uint32_t c = 0; c < out.lanes; ++c) {
                if (out.scalar == IrType::Float32) {
                    out.regs[c] = fFn.emitUnary(IrOp::FNeg, IrType::Float32, v.regs[c]);
                } else {
                    uint32_t z = fFn.emitConstI32(0);
                    out.regs[c] = fFn.emitBinary(IrOp::ISub, out.scalar, z, v.regs[c]);
                }
            }
            return out;
        }
        if (match(TokKind::Plus)) {
            return parseUnary();
        }
        return parsePostfix();
    }

    MslValue parsePostfix() {
        MslValue val = parsePrimary();
        while (!atEnd()) {
            if (match(TokKind::Dot)) {
                if (peek().kind != TokKind::Ident) break;
                const std::string member = advance().text;

                // Texture method: tex.sample(sampler, uv)
                if (val.isTexture && member == "sample" && match(TokKind::LParen)) {
                    MslValue smpArg = parseExpression();
                    match(TokKind::Comma);
                    MslValue uvArg = parseExpression();
                    // Ignore optional extra args (level/bias)
                    while (match(TokKind::Comma)) { (void)parseExpression(); }
                    expect(TokKind::RParen);

                    IrInst smp {};
                    smp.op = IrOp::SampleTexture4;
                    smp.type = IrType::Float32;
                    smp.imm0 = val.bindingIndex;
                    smp.imm1 = smpArg.isSampler ? smpArg.bindingIndex : 0U;
                    smp.src[0] = (uvArg.lanes >= 1U) ? ensureFloatReg(uvArg.regs[0], uvArg.scalar) : fFn.emitConstF32(0.0f);
                    smp.src[1] = (uvArg.lanes >= 2U) ? ensureFloatReg(uvArg.regs[1], uvArg.scalar) : fFn.emitConstF32(0.0f);
                    smp.dst = fFn.allocVreg();
                    smp.dstExtra[0] = fFn.allocVreg();
                    smp.dstExtra[1] = fFn.allocVreg();
                    smp.dstExtra[2] = fFn.allocVreg();
                    fFn.emit(smp);

                    MslValue res {};
                    res.scalar = IrType::Float32;
                    res.lanes = 4U;
                    res.regs[0] = smp.dst;
                    res.regs[1] = smp.dstExtra[0];
                    res.regs[2] = smp.dstExtra[1];
                    res.regs[3] = smp.dstExtra[2];
                    val = res;
                    continue;
                }

                // Struct field access
                if (val.isStruct) {
                    auto it = val.fields.find(member);
                    if (it != val.fields.end()) {
                        val = it->second;
                        continue;
                    }
                }

                // Vector swizzle (.x, .xy, .rgb, .rgba, .xyzw, etc.)
                if (val.lanes > 0U && member.size() >= 1U && member.size() <= 4U) {
                    MslValue sw {};
                    sw.scalar = val.scalar;
                    sw.lanes = static_cast<uint32_t>(member.size());
                    for (size_t k = 0; k < member.size(); ++k) {
                        uint32_t lane = 0U;
                        switch (member[k]) {
                            case 'x': case 'r': lane = 0U; break;
                            case 'y': case 'g': lane = 1U; break;
                            case 'z': case 'b': lane = 2U; break;
                            case 'w': case 'a': lane = 3U; break;
                            default: lane = 0U; break;
                        }
                        sw.regs[k] = (lane < val.lanes) ? val.regs[lane] : val.regs[0];
                    }
                    val = sw;
                    continue;
                }
            } else if (match(TokKind::LBracket)) {
                MslValue idx = parseExpression();
                expect(TokKind::RBracket);
                if (val.isBuffer) {
                    MslValue elem {};
                    elem.scalar = val.elemType.scalar;
                    elem.lanes = std::min(4U, std::max(1U, val.elemType.lanes));
                    for (uint32_t c = 0; c < elem.lanes; ++c) {
                        uint32_t elemIdx = idx.regs[0];
                        if (elem.lanes > 1U) {
                            uint32_t s = fFn.emitConstU32(elem.lanes);
                            uint32_t b = fFn.emitBinary(IrOp::IMul, IrType::Uint32, idx.regs[0], s);
                            uint32_t o = fFn.emitConstU32(c);
                            elemIdx = fFn.emitBinary(IrOp::IAdd, IrType::Uint32, b, o);
                        }
                        IrInst ld {};
                        ld.op = IrOp::LoadBuffer;
                        ld.type = elem.scalar;
                        ld.dst = fFn.allocVreg();
                        ld.imm0 = val.bindingIndex;
                        ld.src[0] = elemIdx;
                        elem.regs[c] = fFn.emit(ld);
                    }
                    val = elem;
                } else if (idx.hasConstInt && idx.constInt >= 0 &&
                           static_cast<uint32_t>(idx.constInt) < val.lanes) {
                    MslValue sc {};
                    sc.scalar = val.scalar;
                    sc.lanes = 1;
                    sc.regs[0] = val.regs[idx.constInt];
                    val = sc;
                }
            } else {
                break;
            }
        }
        return val;
    }

    MslValue parsePrimary() {
        if (peek().kind == TokKind::FloatLit) {
            return makeConstF32(static_cast<float>(advance().numVal));
        }
        if (peek().kind == TokKind::IntLit) {
            return makeConstInt(static_cast<int32_t>(advance().intVal), IrType::Int32);
        }
        if (match(TokKind::LParen)) {
            MslValue v = parseExpression();
            expect(TokKind::RParen);
            return v;
        }
        if (peek().kind == TokKind::Ident) {
            const std::string name = advance().text;
            if (peek().kind == TokKind::LParen) {
                return parseCall(name);
            }
            auto it = fVars.find(name);
            if (it != fVars.end()) {
                return it->second;
            }
        }
        return makeConstF32(0.0f);
    }

    MslValue parseCall(const std::string &name) {
        expect(TokKind::LParen);
        std::vector<MslValue> args;
        if (peek().kind != TokKind::RParen) {
            do {
                args.push_back(parseExpression());
            } while (match(TokKind::Comma));
        }
        expect(TokKind::RParen);

        // Vector / scalar type constructors: float2, float3, float4, float, int, uint
        MslTypeInfo ti {};
        if (isBuiltinTypeName(name, ti) && ti.lanes >= 1U && ti.lanes <= 4U) {
            MslValue out {};
            out.scalar = ti.scalar;
            out.lanes = ti.lanes;
            uint32_t cur = 0U;
            for (const auto &a : args) {
                for (uint32_t c = 0; c < a.lanes && cur < out.lanes; ++c) {
                    out.regs[cur++] = (ti.scalar == IrType::Float32)
                                    ? ensureFloatReg(a.regs[c], a.scalar) : a.regs[c];
                }
            }
            // Splat single scalar across all lanes if only 1 value was given
            if (cur == 1U && out.lanes > 1U) {
                for (uint32_t c = 1U; c < out.lanes; ++c) out.regs[c] = out.regs[0];
            } else {
                while (cur < out.lanes) out.regs[cur++] = fFn.emitConstF32(0.0f);
            }
            return out;
        }

        // Builtin math intrinsics
        auto applyUnaryIntrinsic = [&](IrOp op) -> MslValue {
            if (args.empty()) return makeConstF32(0.0f);
            MslValue out {};
            out.scalar = IrType::Float32;
            out.lanes = std::min(4U, std::max(1U, args[0].lanes));
            for (uint32_t c = 0; c < out.lanes; ++c) {
                out.regs[c] = fFn.emitUnary(op, IrType::Float32, ensureFloatReg(args[0].regs[c], args[0].scalar));
            }
            return out;
        };

        auto applyBinaryIntrinsic = [&](IrOp op) -> MslValue {
            if (args.size() < 2U) return makeConstF32(0.0f);
            const uint32_t lanes = std::min(4U, std::max(args[0].lanes, args[1].lanes));
            MslValue out {};
            out.scalar = IrType::Float32;
            out.lanes = std::max(1U, lanes);
            for (uint32_t c = 0; c < out.lanes; ++c) {
                uint32_t r0 = ensureFloatReg(c < args[0].lanes ? args[0].regs[c] : args[0].regs[0], args[0].scalar);
                uint32_t r1 = ensureFloatReg(c < args[1].lanes ? args[1].regs[c] : args[1].regs[0], args[1].scalar);
                out.regs[c] = fFn.emitBinary(op, IrType::Float32, r0, r1);
            }
            return out;
        };

        if (name == "abs")   return applyUnaryIntrinsic(IrOp::FAbs);
        if (name == "sqrt")  return applyUnaryIntrinsic(IrOp::FSqrt);
        if (name == "rsqrt") return applyUnaryIntrinsic(IrOp::FRsq);
        if (name == "sin")   return applyUnaryIntrinsic(IrOp::FSin);
        if (name == "cos")   return applyUnaryIntrinsic(IrOp::FCos);
        if (name == "exp2")  return applyUnaryIntrinsic(IrOp::FExp2);
        if (name == "log2")  return applyUnaryIntrinsic(IrOp::FLog2);
        if (name == "min")   return applyBinaryIntrinsic(IrOp::FMin);
        if (name == "max")   return applyBinaryIntrinsic(IrOp::FMax);
        if (name == "pow")   return applyBinaryIntrinsic(IrOp::FPow);

        if (name == "clamp" && args.size() >= 3U) {
            MslValue lo = applyBinaryOp(TokKind::Plus, makeConstF32(0.0f), args[1]);
            (void)lo;
            const uint32_t lanes = std::min(4U, std::max(1U, args[0].lanes));
            MslValue out {};
            out.scalar = IrType::Float32;
            out.lanes = lanes;
            for (uint32_t c = 0; c < lanes; ++c) {
                uint32_t x = ensureFloatReg(args[0].regs[c], args[0].scalar);
                uint32_t mn = ensureFloatReg(c < args[1].lanes ? args[1].regs[c] : args[1].regs[0], args[1].scalar);
                uint32_t mx = ensureFloatReg(c < args[2].lanes ? args[2].regs[c] : args[2].regs[0], args[2].scalar);
                uint32_t t = fFn.emitBinary(IrOp::FMax, IrType::Float32, x, mn);
                out.regs[c] = fFn.emitBinary(IrOp::FMin, IrType::Float32, t, mx);
            }
            return out;
        }

        if (name == "saturate" && args.size() >= 1U) {
            const uint32_t lanes = std::min(4U, std::max(1U, args[0].lanes));
            uint32_t z = fFn.emitConstF32(0.0f);
            uint32_t o = fFn.emitConstF32(1.0f);
            MslValue out {};
            out.scalar = IrType::Float32;
            out.lanes = lanes;
            for (uint32_t c = 0; c < lanes; ++c) {
                uint32_t x = ensureFloatReg(args[0].regs[c], args[0].scalar);
                uint32_t t = fFn.emitBinary(IrOp::FMax, IrType::Float32, x, z);
                out.regs[c] = fFn.emitBinary(IrOp::FMin, IrType::Float32, t, o);
            }
            return out;
        }

        if (name == "mix" && args.size() >= 3U) {
            // mix(a, b, t) = a + (b - a) * t
            MslValue diff = applyBinaryOp(TokKind::Minus, args[1], args[0]);
            MslValue scaled = applyBinaryOp(TokKind::Star, diff, args[2]);
            return applyBinaryOp(TokKind::Plus, args[0], scaled);
        }

        if (name == "dot" && args.size() >= 2U) {
            const uint32_t lanes = std::min(4U, std::min(args[0].lanes, args[1].lanes));
            if (lanes == 0U) return makeConstF32(0.0f);
            uint32_t acc = fFn.emitBinary(IrOp::FMul, IrType::Float32,
                                          ensureFloatReg(args[0].regs[0], args[0].scalar),
                                          ensureFloatReg(args[1].regs[0], args[1].scalar));
            for (uint32_t c = 1U; c < lanes; ++c) {
                uint32_t p = fFn.emitBinary(IrOp::FMul, IrType::Float32,
                                            ensureFloatReg(args[0].regs[c], args[0].scalar),
                                            ensureFloatReg(args[1].regs[c], args[1].scalar));
                acc = fFn.emitBinary(IrOp::FAdd, IrType::Float32, acc, p);
            }
            return makeScalarF32(acc);
        }

        if (name == "length" && args.size() >= 1U) {
            const uint32_t lanes = std::min(4U, std::max(1U, args[0].lanes));
            uint32_t acc = fFn.emitBinary(IrOp::FMul, IrType::Float32,
                                          ensureFloatReg(args[0].regs[0], args[0].scalar),
                                          ensureFloatReg(args[0].regs[0], args[0].scalar));
            for (uint32_t c = 1U; c < lanes; ++c) {
                uint32_t v = ensureFloatReg(args[0].regs[c], args[0].scalar);
                uint32_t p = fFn.emitBinary(IrOp::FMul, IrType::Float32, v, v);
                acc = fFn.emitBinary(IrOp::FAdd, IrType::Float32, acc, p);
            }
            return makeScalarF32(fFn.emitUnary(IrOp::FSqrt, IrType::Float32, acc));
        }

        if (name == "normalize" && args.size() >= 1U) {
            const uint32_t lanes = std::min(4U, std::max(1U, args[0].lanes));
            uint32_t acc = fFn.emitBinary(IrOp::FMul, IrType::Float32,
                                          ensureFloatReg(args[0].regs[0], args[0].scalar),
                                          ensureFloatReg(args[0].regs[0], args[0].scalar));
            for (uint32_t c = 1U; c < lanes; ++c) {
                uint32_t v = ensureFloatReg(args[0].regs[c], args[0].scalar);
                uint32_t p = fFn.emitBinary(IrOp::FMul, IrType::Float32, v, v);
                acc = fFn.emitBinary(IrOp::FAdd, IrType::Float32, acc, p);
            }
            uint32_t invLen = fFn.emitUnary(IrOp::FRsq, IrType::Float32, acc);
            MslValue out {};
            out.scalar = IrType::Float32;
            out.lanes = lanes;
            for (uint32_t c = 0; c < lanes; ++c) {
                out.regs[c] = fFn.emitBinary(IrOp::FMul, IrType::Float32,
                                             ensureFloatReg(args[0].regs[c], args[0].scalar), invLen);
            }
            return out;
        }

        return makeConstF32(0.0f);
    }
};

} // namespace

std::vector<MslEntryPointInfo> listMslEntryPoints(const std::string &source) {
    const auto toks = tokenizeMsl(source);
    MslParser parser(toks);
    return parser.scanEntryPoints();
}

IrFunction compileMslToIr(const std::string &source, const std::string &entryName) {
    const auto toks = tokenizeMsl(source);
    MslParser parser(toks);
    return parser.compile(entryName);
}

} // namespace IntelXe::Gen12
