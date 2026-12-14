#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "IntelXeGen12Pipeline.hpp"
#include "IntelXeShaderIR.hpp"

namespace IntelXe::Gen12 {

struct MetalLibrarySummary {
    bool isMetallib = false;    // "MTLB" magic
    bool isLlvmBitcode = false; // "BC\xc0\xde" magic
    uint32_t versionMajor = 0;
    uint32_t versionMinor = 0;
    size_t byteLength = 0;
    std::vector<std::string> functionNames;
};

// Inspect raw Metal AIR / metallib payload and extract function names from MTLB header
MetalLibrarySummary inspectMetalBinary(const void *data, size_t length);

// Compile Metal Shading Language (MSL) source directly to Gen12 EU ISA (with SWSB)
CompiledGen12Shader compileMslSourceToGen12Isa(const std::string &mslSource,
                                               const std::string &funcName,
                                               ShaderStage fallbackStage,
                                               std::string *outError = nullptr);

// Compile a Metal shader function from raw AIR / MTLB binary (or fallback builtin) into Gen12 EU ISA
CompiledGen12Shader compileAirToGen12Isa(const char *funcName, bool isFragment,
                                         const MetalLibrarySummary *libSummary = nullptr,
                                         const void *rawAirData = nullptr,
                                         size_t rawAirLength = 0,
                                         bool isCompute = false);

} // namespace IntelXe::Gen12
