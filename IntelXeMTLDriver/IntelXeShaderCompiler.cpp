#include "IntelXeShaderCompiler.hpp"

#include <cstring>

namespace IntelXe::Gen12 {

MetalLibrarySummary inspectMetalBinary(const void *data, size_t length) {
    MetalLibrarySummary out {};
    out.byteLength = length;
    if (!data || length < 8U) {
        return out;
    }
    const auto *b = static_cast<const uint8_t *>(data);
    if (b[0] == 'M' && b[1] == 'T' && b[2] == 'L' && b[3] == 'B') {
        out.isMetallib = true;
        out.versionMajor = static_cast<uint32_t>(b[4]) | (static_cast<uint32_t>(b[5]) << 8);
        out.versionMinor = static_cast<uint32_t>(b[6]) | (static_cast<uint32_t>(b[7]) << 8);
    } else if (b[0] == 0x42U && b[1] == 0x43U && b[2] == 0xC0U && b[3] == 0xDEU) {
        out.isLlvmBitcode = true;
    }
    return out;
}

CompiledGen12Shader compileAirToGen12Isa(const char *funcName, bool isFragment,
                                         const MetalLibrarySummary *libSummary) {
    (void)libSummary;
    // Delegates to our Gen12 EU ISA kernel emitter (Stage K.3 scaffold; ready to plug
    // into an LLVM/SPIR-V -> Mesa brw_compiler Gen12 backend for arbitrary AIR shaders).
    return compileMetalFunctionToGen12(funcName, isFragment);
}

} // namespace IntelXe::Gen12
