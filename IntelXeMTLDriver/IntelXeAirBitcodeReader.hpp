#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "IntelXeShaderIR.hpp"

namespace IntelXe::Gen12 {

struct AirFunctionEntry {
    std::string name;
    ShaderStage stage = ShaderStage::Fragment;
    uint64_t bitcodeOffset = 0;
    uint64_t bitcodeSize = 0;
};

struct AirParseResult {
    bool isMetallib = false;
    bool isLlvmBitcode = false;
    uint32_t versionMajor = 0;
    uint32_t versionMinor = 0;
    std::vector<AirFunctionEntry> functions;
    IrFunction loweredIr;
    bool irLowered = false;
    std::string diagnostic;
};

// Inspects an MTLB / Fat Mach-O / raw LLVM Bitcode ("BC\xc0\xde") payload and extracts
// function entries and bitcode slice offsets.
AirParseResult inspectAirPayload(const void *data, size_t length);

// Parses an LLVM Bitcode stream (or extracts the matching function from an MTLB container)
// and lowers supported AIR/LLVM instructions into SSA IrFunction.
AirParseResult decodeAirBitcodeToIr(const void *data, size_t length,
                                    const std::string &funcName,
                                    ShaderStage hintStage);

} // namespace IntelXe::Gen12
