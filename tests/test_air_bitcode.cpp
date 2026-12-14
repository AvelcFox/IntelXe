#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "IntelXeMTLDriver/IntelXeAirBitcodeReader.hpp"
#include "IntelXeMTLDriver/IntelXeGen12Isa.hpp"
#include "IntelXeMTLDriver/IntelXeShaderCompiler.hpp"

using namespace IntelXe::Gen12;

namespace {

// Minimal LLVM Bitstream writer to construct valid BC\xc0\xde modules for unit testing.
class BitWriter {
public:
    void writeBits(uint64_t val, uint32_t numBits) {
        for (uint32_t i = 0; i < numBits; ++i) {
            const uint32_t byteIdx = static_cast<uint32_t>(fBitPos >> 3);
            const uint32_t bitIdx = static_cast<uint32_t>(fBitPos & 7U);
            if (byteIdx >= fBytes.size()) {
                fBytes.push_back(0U);
            }
            if ((val >> i) & 1ULL) {
                fBytes[byteIdx] |= static_cast<uint8_t>(1U << bitIdx);
            }
            ++fBitPos;
        }
    }

    void writeVbr(uint64_t val, uint32_t width) {
        const uint64_t threshold = 1ULL << (width - 1U);
        while (val >= threshold) {
            writeBits((val & (threshold - 1U)) | threshold, width);
            val >>= (width - 1U);
        }
        writeBits(val, width);
    }

    void alignTo32() {
        while ((fBitPos & 31U) != 0U) {
            writeBits(0U, 1U);
        }
    }

    size_t enterSubblock(uint32_t curAbbrevWidth, uint32_t blockId, uint32_t newAbbrevWidth) {
        writeBits(1U, curAbbrevWidth); // ENTER_SUBBLOCK
        writeVbr(blockId, 8U);
        writeVbr(newAbbrevWidth, 4U);
        alignTo32();
        const size_t lenWordByteOffset = fBytes.size();
        writeBits(0U, 32U); // placeholder for block length in dwords
        return lenWordByteOffset;
    }

    void exitSubblock(uint32_t subAbbrevWidth, size_t lenWordByteOffset) {
        writeBits(0U, subAbbrevWidth); // END_BLOCK
        alignTo32();
        const uint32_t dwords = static_cast<uint32_t>((fBytes.size() - (lenWordByteOffset + 4U)) / 4U);
        fBytes[lenWordByteOffset + 0U] = static_cast<uint8_t>(dwords & 0xFFU);
        fBytes[lenWordByteOffset + 1U] = static_cast<uint8_t>((dwords >> 8U) & 0xFFU);
        fBytes[lenWordByteOffset + 2U] = static_cast<uint8_t>((dwords >> 16U) & 0xFFU);
        fBytes[lenWordByteOffset + 3U] = static_cast<uint8_t>((dwords >> 24U) & 0xFFU);
    }

    void emitUnabbrevRecord(uint32_t abbrevWidth, uint32_t code, const std::vector<uint64_t> &ops) {
        writeBits(3U, abbrevWidth); // UNABBREV_RECORD
        writeVbr(code, 6U);
        writeVbr(ops.size(), 6U);
        for (uint64_t op : ops) {
            writeVbr(op, 6U);
        }
    }

    const std::vector<uint8_t> &bytes() const { return fBytes; }

private:
    std::vector<uint8_t> fBytes;
    size_t fBitPos = 0;
};

uint32_t f32Bits(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

std::vector<uint8_t> buildSyntheticAirModule() {
    BitWriter bw;
    // LLVM Bitcode magic: "BC\xc0\xde"
    bw.writeBits(0x42U, 8U);
    bw.writeBits(0x43U, 8U);
    bw.writeBits(0xC0U, 8U);
    bw.writeBits(0xDEU, 8U);

    const size_t modPatch = bw.enterSubblock(2U, 8U /* MODULE_BLOCK */, 3U);

    // CONSTANTS_BLOCK (ID 11): 0.25f, 0.5f, 1.0f
    const size_t cstPatch = bw.enterSubblock(3U, 11U, 3U);
    bw.emitUnabbrevRecord(3U, 6U /* CST_CODE_FLOAT */, {f32Bits(0.25f)});
    bw.emitUnabbrevRecord(3U, 6U /* CST_CODE_FLOAT */, {f32Bits(0.50f)});
    bw.emitUnabbrevRecord(3U, 6U /* CST_CODE_FLOAT */, {f32Bits(1.00f)});
    bw.exitSubblock(3U, cstPatch);

    // VALUE_SYMTAB_BLOCK (ID 14): function 0 -> "air_frag_add"
    const size_t vstPatch = bw.enterSubblock(3U, 14U, 3U);
    std::vector<uint64_t> vstOps = {0ULL};
    const char *sym = "air_frag_add";
    for (size_t i = 0; sym[i] != '\0'; ++i) vstOps.push_back(static_cast<uint8_t>(sym[i]));
    bw.emitUnabbrevRecord(3U, 1U /* VST_CODE_ENTRY */, vstOps);
    bw.exitSubblock(3U, vstPatch);

    // FUNCTION_BLOCK (ID 12):
    //   val 0 = 0.25f, val 1 = 0.50f, val 2 = 1.00f
    //   val 3 = fadd(val 0, val 1)  -> rel ids: cur=3 -> 3, 2
    //   val 4 = fmul(val 3, val 2)  -> rel ids: cur=4 -> 1, 2
    //   ret val 4                   -> rel id:  cur=5 -> 1
    const size_t fnPatch = bw.enterSubblock(3U, 12U, 3U);
    bw.emitUnabbrevRecord(3U, 2U /* BINOP */, {3ULL, 2ULL, 0ULL /* FADD */});
    bw.emitUnabbrevRecord(3U, 2U /* BINOP */, {1ULL, 2ULL, 2ULL /* FMUL */});
    bw.emitUnabbrevRecord(3U, 10U /* RET */,  {1ULL});
    bw.exitSubblock(3U, fnPatch);

    bw.exitSubblock(3U, modPatch);
    return bw.bytes();
}

void writeLe16(std::vector<uint8_t> &buf, size_t off, uint16_t v) {
    buf[off + 0] = static_cast<uint8_t>(v & 0xFFU);
    buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
}
void writeLe64(std::vector<uint8_t> &buf, size_t off, uint64_t v) {
    for (size_t i = 0; i < 8U; ++i) {
        buf[off + i] = static_cast<uint8_t>((v >> (i * 8U)) & 0xFFU);
    }
}

std::vector<uint8_t> wrapInMetallib(const std::string &fnName, uint8_t typeKind,
                                    const std::vector<uint8_t> &bitcode) {
    std::vector<uint8_t> mtlb(88U, 0U);
    mtlb[0] = 'M'; mtlb[1] = 'T'; mtlb[2] = 'L'; mtlb[3] = 'B';
    writeLe16(mtlb, 4U, 2U); // major 2
    writeLe16(mtlb, 6U, 6U); // minor 6

    const uint64_t fnListOff = mtlb.size();
    // NAME record
    mtlb.push_back('N'); mtlb.push_back('A'); mtlb.push_back('M'); mtlb.push_back('E');
    const uint16_t nlen = static_cast<uint16_t>(fnName.size() + 1U);
    mtlb.push_back(static_cast<uint8_t>(nlen & 0xFFU));
    mtlb.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFFU));
    for (char ch : fnName) mtlb.push_back(static_cast<uint8_t>(ch));
    mtlb.push_back(0U);

    // TYPE record
    mtlb.push_back('T'); mtlb.push_back('Y'); mtlb.push_back('P'); mtlb.push_back('E');
    mtlb.push_back(1U); mtlb.push_back(0U);
    mtlb.push_back(typeKind);

    // OFFT record (24 bytes: pub=0, priv=0, bcOff=0)
    mtlb.push_back('O'); mtlb.push_back('F'); mtlb.push_back('F'); mtlb.push_back('T');
    mtlb.push_back(24U); mtlb.push_back(0U);
    for (int i = 0; i < 24; ++i) mtlb.push_back(0U);

    // ENDT
    mtlb.push_back('E'); mtlb.push_back('N'); mtlb.push_back('D'); mtlb.push_back('T');
    const uint64_t fnListSize = mtlb.size() - fnListOff;

    const uint64_t bcSectionOff = mtlb.size();
    mtlb.insert(mtlb.end(), bitcode.begin(), bitcode.end());
    const uint64_t bcSectionSize = bitcode.size();

    writeLe64(mtlb, 24U, fnListOff);
    writeLe64(mtlb, 32U, fnListSize);
    writeLe64(mtlb, 72U, bcSectionOff);
    writeLe64(mtlb, 80U, bcSectionSize);
    return mtlb;
}

} // namespace

int main() {
    const std::vector<uint8_t> rawBc = buildSyntheticAirModule();

    // 1. Direct LLVM Bitcode decode -> IR -> Gen12 EU ISA
    const AirParseResult direct = decodeAirBitcodeToIr(
        rawBc.data(), rawBc.size(), "air_frag_add", ShaderStage::Fragment);
    assert(direct.isLlvmBitcode);
    assert(direct.irLowered);
    assert(direct.loweredIr.valid);
    assert(!direct.loweredIr.instructions.empty());

    const IsaLoweringResult directIsa = compileIrToGen12Isa(direct.loweredIr);
    assert(directIsa.valid);
    assert(decodeEuSendEot(&directIsa.instructions[directIsa.instructions.size() - 4U]));

    // 2. Full MTLB container wrapping the LLVM Bitcode module
    const std::vector<uint8_t> mtlb = wrapInMetallib("air_frag_add", 1U /* Fragment */, rawBc);
    const MetalLibrarySummary summary = inspectMetalBinary(mtlb.data(), mtlb.size());
    assert(summary.isMetallib);
    assert(summary.versionMajor == 2U);
    assert(summary.versionMinor == 6U);
    assert(summary.functionNames.size() == 1U);
    assert(summary.functionNames[0] == "air_frag_add");

    const CompiledGen12Shader compiled = compileAirToGen12Isa(
        "air_frag_add", true, &summary, mtlb.data(), mtlb.size());
    assert(!compiled.euInstructions.empty());
    assert(compiled.dispatchWidth == 16U);
    assert(decodeEuSendEot(&compiled.euInstructions[compiled.euInstructions.size() - 4U]));

    // 3. Corrupted / truncated payload must fail cleanly without crashing
    const uint8_t garbage[] = {0x42U, 0x43U, 0xC0U, 0xDEU, 0xFFU, 0xFFU, 0xFFU, 0xFFU};
    const AirParseResult bad = decodeAirBitcodeToIr(garbage, sizeof(garbage), "bad", ShaderStage::Fragment);
    assert(!bad.irLowered);
    assert(!bad.diagnostic.empty());

    std::puts("[PASS] Metal MTLB container & LLVM AIR bitcode reader -> Gen12 ISA tests");
    return 0;
}
