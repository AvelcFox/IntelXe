#pragma once

#include <string>
#include <vector>

#include "IntelXeShaderIR.hpp"

namespace IntelXe::Gen12 {

struct MslEntryPointInfo {
    std::string name;
    ShaderStage stage = ShaderStage::Fragment;
};

// Scans Metal Shading Language (MSL) source and returns all vertex/fragment/kernel entry points.
std::vector<MslEntryPointInfo> listMslEntryPoints(const std::string &source);

// Parses and lowers an MSL entry point into an optimized SSA IrFunction.
IrFunction compileMslToIr(const std::string &source, const std::string &entryName);

} // namespace IntelXe::Gen12
