#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "IntelXeGen12Pipeline.hpp"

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

// Compile a Metal shader function (from AIR metadata or source) into Gen12 EU ISA
CompiledGen12Shader compileAirToGen12Isa(const char *funcName, bool isFragment,
                                         const MetalLibrarySummary *libSummary = nullptr);

} // namespace IntelXe::Gen12
