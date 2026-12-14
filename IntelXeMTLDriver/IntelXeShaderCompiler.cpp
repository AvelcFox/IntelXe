#include "IntelXeShaderCompiler.hpp"
#include "IntelXeAirBitcodeReader.hpp"
#include "IntelXeGen12Isa.hpp"
#include "IntelXeMslFrontend.hpp"

#include <cstring>

namespace IntelXe::Gen12 {

MetalLibrarySummary inspectMetalBinary(const void *data, size_t length) {
    MetalLibrarySummary out {};
    out.byteLength = length;
    const AirParseResult parsed = inspectAirPayload(data, length);
    out.isMetallib = parsed.isMetallib;
    out.isLlvmBitcode = parsed.isLlvmBitcode;
    out.versionMajor = parsed.versionMajor;
    out.versionMinor = parsed.versionMinor;
    out.functionNames.reserve(parsed.functions.size());
    for (const auto &fn : parsed.functions) {
        out.functionNames.push_back(fn.name);
    }
    return out;
}

CompiledGen12Shader compileMslSourceToGen12Isa(const std::string &mslSource,
                                               const std::string &funcName,
                                               ShaderStage fallbackStage,
                                               std::string *outError) {
    IrFunction ir = compileMslToIr(mslSource, funcName);
    if (ir.valid) {
        const IsaLoweringResult isa = compileIrToGen12Isa(ir);
        if (isa.valid) {
            CompiledGen12Shader out {};
            if (ir.stage == ShaderStage::Vertex) {
                out.kind = BuiltinShaderKind::PassThroughVS;
            } else if (ir.usesSampler) {
                out.kind = BuiltinShaderKind::TexturedQuadPS;
            } else {
                out.kind = BuiltinShaderKind::SolidColorPS;
            }
            out.euInstructions = isa.instructions;
            out.grfCount = isa.grfCount;
            out.dispatchWidth = isa.dispatchWidth;
            return out;
        }
        if (outError) {
            *outError = isa.error;
        }
    } else if (outError) {
        *outError = ir.error;
    }

    // Clean fallback to verified Gen12 builtin kernel if MSL parsing failed
    const bool isFrag = (fallbackStage == ShaderStage::Fragment);
    return compileAirToGen12Isa(funcName.c_str(), isFrag, nullptr, nullptr, 0,
                                fallbackStage == ShaderStage::Compute);
}

CompiledGen12Shader compileAirToGen12Isa(const char *funcName, bool isFragment,
                                         const MetalLibrarySummary *libSummary,
                                         const void *rawAirData,
                                         size_t rawAirLength,
                                         bool isCompute) {
    (void)libSummary;
    const ShaderStage stage = isCompute ? ShaderStage::Compute
                                        : (isFragment ? ShaderStage::Fragment : ShaderStage::Vertex);

    // Attempt full AIR LLVM bitcode decoding -> SSA IR -> Gen12 EU ISA first
    if (rawAirData && rawAirLength >= 8U) {
        const AirParseResult decoded = decodeAirBitcodeToIr(
            rawAirData, rawAirLength, funcName ? std::string(funcName) : std::string(), stage);
        if (decoded.irLowered && decoded.loweredIr.valid) {
            const IsaLoweringResult isa = compileIrToGen12Isa(decoded.loweredIr);
            if (isa.valid) {
                CompiledGen12Shader out {};
                out.kind = isFragment ? (decoded.loweredIr.usesSampler ? BuiltinShaderKind::TexturedQuadPS
                                                                       : BuiltinShaderKind::SolidColorPS)
                                      : BuiltinShaderKind::PassThroughVS;
                out.euInstructions = isa.instructions;
                out.grfCount = isa.grfCount;
                out.dispatchWidth = isa.dispatchWidth;
                return out;
            }
        }
    }

    // Fallback to verified builtin Gen12 EU ISA kernels
    CompiledGen12Shader out = compileMetalFunctionToGen12(funcName, isFragment);
    if (isCompute) {
        IrFunction emptyCs {};
        emptyCs.name = funcName ? funcName : "compute_noop";
        emptyCs.stage = ShaderStage::Compute;
        emptyCs.valid = true;
        const IsaLoweringResult isa = compileIrToGen12Isa(emptyCs);
        out.euInstructions = isa.instructions;
        out.grfCount = isa.grfCount;
        out.dispatchWidth = 8U;
    } else if (!isFragment) {
        out.euInstructions = assembleGen12PassThroughVs();
        out.dispatchWidth = 8U;
    } else if (out.kind == BuiltinShaderKind::AlphaCompositePS ||
               out.kind == BuiltinShaderKind::TexturedQuadPS) {
        out.euInstructions = assembleGen12TexturedCompositePs();
        out.dispatchWidth = 16U;
    } else {
        out.euInstructions = assembleGen12SolidColorPs();
        out.dispatchWidth = 16U;
    }
    return out;
}

} // namespace IntelXe::Gen12
