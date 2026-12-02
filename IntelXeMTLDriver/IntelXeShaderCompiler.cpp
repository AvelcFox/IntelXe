#include "IntelXeShaderCompiler.hpp"
#include "IntelXeGen12Isa.hpp"

#include <cstring>

namespace IntelXe::Gen12 {

static uint32_t readLe32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

static uint32_t readBe32(const uint8_t *p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

static uint64_t readLe64(const uint8_t *p) {
    return static_cast<uint64_t>(readLe32(p)) |
           (static_cast<uint64_t>(readLe32(p + 4)) << 32);
}

MetalLibrarySummary inspectMetalBinary(const void *data, size_t length) {
    MetalLibrarySummary out {};
    out.byteLength = length;
    if (!data || length < 8U) {
        return out;
    }
    const auto *b = static_cast<const uint8_t *>(data);
    if (b[0] == 0xCAU && b[1] == 0xFEU && b[2] == 0xBAU && b[3] == 0xBEU) {
        const uint32_t nfat = readBe32(b + 4);
        if (nfat > 0U && nfat <= 64U && static_cast<size_t>(nfat) * 20U + 8U <= length) {
            for (uint32_t i = 0; i < nfat; ++i) {
                const uint8_t *arch = b + 8U + i * 20U;
                const uint32_t off = readBe32(arch + 8U);
                const uint32_t sz = readBe32(arch + 12U);
                if (off < length && sz >= 8U && static_cast<size_t>(sz) <= length - off) {
                    const uint8_t *slice = b + off;
                    if (slice[0] == 'M' && slice[1] == 'T' && slice[2] == 'L' && slice[3] == 'B') {
                        MetalLibrarySummary sub = inspectMetalBinary(slice, sz);
                        sub.byteLength = length;
                        return sub;
                    }
                }
            }
        }
        return out;
    }
    if (b[0] == 'M' && b[1] == 'T' && b[2] == 'L' && b[3] == 'B') {
        out.isMetallib = true;
        out.versionMajor = static_cast<uint32_t>(b[4]) | (static_cast<uint32_t>(b[5]) << 8);
        out.versionMinor = static_cast<uint32_t>(b[6]) | (static_cast<uint32_t>(b[7]) << 8);
        // MTLB header (88 bytes): function list offset at +24 (u64), size at +32 (u64)
        if (length >= 48U) {
            const uint64_t fnOff = readLe64(b + 24);
            const uint64_t fnSize = readLe64(b + 32);
            if (fnOff < length && fnSize > 4U &&
                fnSize <= static_cast<uint64_t>(length) - fnOff) {
                const uint8_t *cur = b + fnOff;
                const uint8_t *end = cur + fnSize;
                // Scan for "NAME" tag records inside the MTLB function list
                while (cur + 8 <= end && out.functionNames.size() < 256U) {
                    if (cur[0] == 'N' && cur[1] == 'A' && cur[2] == 'M' && cur[3] == 'E') {
                        const uint16_t nameLen = static_cast<uint16_t>(cur[4]) |
                                                 (static_cast<uint16_t>(cur[5]) << 8);
                        if (nameLen > 1U && cur + 6U + nameLen <= end) {
                            const char *s = reinterpret_cast<const char *>(cur + 6U);
                            size_t slen = 0;
                            while (slen < nameLen && s[slen] != '\0') {
                                ++slen;
                            }
                            if (slen > 0U) {
                                out.functionNames.emplace_back(s, slen);
                            }
                            cur += 6U + nameLen;
                            continue;
                        }
                    }
                    ++cur;
                }
            }
        }
    } else if (b[0] == 0x42U && b[1] == 0x43U && b[2] == 0xC0U && b[3] == 0xDEU) {
        out.isLlvmBitcode = true;
    }
    return out;
}

CompiledGen12Shader compileAirToGen12Isa(const char *funcName, bool isFragment,
                                         const MetalLibrarySummary *libSummary) {
    (void)libSummary;
    CompiledGen12Shader out = compileMetalFunctionToGen12(funcName, isFragment);
    if (!isFragment) {
        out.euInstructions = assembleGen12PassThroughVs();
    } else if (out.kind == BuiltinShaderKind::AlphaCompositePS ||
               out.kind == BuiltinShaderKind::TexturedQuadPS) {
        out.euInstructions = assembleGen12TexturedCompositePs();
    } else {
        out.euInstructions = assembleGen12SolidColorPs();
    }
    return out;
}

} // namespace IntelXe::Gen12
