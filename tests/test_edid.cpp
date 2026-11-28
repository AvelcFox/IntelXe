#include "../IntelXeFramebuffer/IntelXeEDID.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <array>

using namespace IntelXe;

namespace {

std::array<uint8_t, kEdidBlockSize> makeSyntheticEdid(
    uint8_t ver, uint8_t rev,
    uint16_t mfgRaw,
    uint16_t pclk10Khz, uint16_t hActive, uint16_t hBlank,
    uint16_t vActive, uint16_t vBlank) {
    std::array<uint8_t, kEdidBlockSize> edid {};
    // Header
    const uint8_t hdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    std::memcpy(edid.data(), hdr, 8);
    // Manufacturer (big-endian)
    edid[8] = static_cast<uint8_t>((mfgRaw >> 8) & 0xFF);
    edid[9] = static_cast<uint8_t>(mfgRaw & 0xFF);
    // Product & serial
    edid[10] = 0x34; edid[11] = 0x12;
    edid[16] = 10;   // week
    edid[17] = 30;   // 2020
    edid[18] = ver;
    edid[19] = rev;

    // DTD #0 at 0x36
    uint8_t *dtd = edid.data() + 0x36;
    dtd[0] = static_cast<uint8_t>(pclk10Khz & 0xFF);
    dtd[1] = static_cast<uint8_t>((pclk10Khz >> 8) & 0xFF);
    dtd[2] = static_cast<uint8_t>(hActive & 0xFF);
    dtd[3] = static_cast<uint8_t>(hBlank & 0xFF);
    dtd[4] = static_cast<uint8_t>((((hActive >> 8) & 0x0F) << 4) | ((hBlank >> 8) & 0x0F));
    dtd[5] = static_cast<uint8_t>(vActive & 0xFF);
    dtd[6] = static_cast<uint8_t>(vBlank & 0xFF);
    dtd[7] = static_cast<uint8_t>((((vActive >> 8) & 0x0F) << 4) | ((vBlank >> 8) & 0x0F));
    dtd[12] = 0x58; // 344 mm
    dtd[13] = 0xC1; // 193 mm
    dtd[14] = 0x10;

    // Checksum
    uint32_t sum = 0;
    for (size_t i = 0; i < 127; ++i) sum += edid[i];
    edid[127] = static_cast<uint8_t>((256U - (sum & 0xFFU)) & 0xFFU);
    return edid;
}

void fixChecksum(std::array<uint8_t, kEdidBlockSize> &edid) {
    uint32_t sum = 0;
    for (size_t i = 0; i < 127; ++i) sum += edid[i];
    edid[127] = static_cast<uint8_t>((256U - (sum & 0xFFU)) & 0xFFU);
}

} // namespace

int main() {
    // 1. Valid EDID 1.3 (AUO: A=1, U=21, O=15 -> (1<<10)|(21<<5)|15 = 0x06AF)
    {
        auto b = makeSyntheticEdid(1, 3, 0x06AF, 13870, 1920, 160, 1080, 31);
        EdidInfo info {};
        assert(IntelXeEDID::parseBaseBlock(b.data(), b.size(), info));
        assert(info.valid && info.headerValid && info.checksumValid && info.manufacturerValid);
        assert(std::strcmp(info.manufacturer, "AUO") == 0);
        assert(info.version == 1 && info.revision == 3);
        assert(info.preferredTiming.valid);
        assert(info.preferredTiming.hActive == 1920 && info.preferredTiming.vActive == 1080);
        assert(info.preferredTiming.pixelClockKhz == 138700);
        std::printf("[PASS] 1. Valid EDID 1.3 (1920x1080)\n");
    }

    // 2. Valid EDID 1.4 (BOE: B=2, O=15, E=5 -> 0x09E5)
    {
        auto b = makeSyntheticEdid(1, 4, 0x09E5, 14850, 1920, 280, 1080, 45);
        EdidInfo info {};
        assert(IntelXeEDID::parseBaseBlock(b.data(), b.size(), info));
        assert(info.valid && info.version == 1 && info.revision == 4);
        assert(std::strcmp(info.manufacturer, "BOE") == 0);
        assert(info.preferredTiming.valid && info.preferredTiming.pixelClockKhz == 148500);
        std::printf("[PASS] 2. Valid EDID 1.4 (1920x1080)\n");
    }

    // 3. Invalid header
    {
        auto b = makeSyntheticEdid(1, 3, 0x06AF, 13870, 1920, 160, 1080, 31);
        b[0] = 0xFF;
        fixChecksum(b);
        EdidInfo info {};
        assert(!IntelXeEDID::parseBaseBlock(b.data(), b.size(), info));
        assert(!info.headerValid && !info.valid);
        std::printf("[PASS] 3. Invalid header rejected\n");
    }

    // 4. Invalid checksum
    {
        auto b = makeSyntheticEdid(1, 3, 0x06AF, 13870, 1920, 160, 1080, 31);
        b[127] ^= 0x01;
        EdidInfo info {};
        assert(!IntelXeEDID::parseBaseBlock(b.data(), b.size(), info));
        assert(info.headerValid && !info.checksumValid && !info.valid);
        std::printf("[PASS] 4. Invalid checksum rejected\n");
    }

    // 5. Corrupted Detailed Timing Descriptor (zero pixel clock)
    {
        auto b = makeSyntheticEdid(1, 4, 0x09E5, 0, 1920, 160, 1080, 31);
        EdidInfo info {};
        assert(IntelXeEDID::parseBaseBlock(b.data(), b.size(), info));
        assert(info.valid && !info.preferredTiming.valid);
        std::printf("[PASS] 5. Corrupted DTD marked invalid\n");
    }

    // 6. Empty buffer
    {
        EdidInfo info {};
        assert(!IntelXeEDID::parseBaseBlock(nullptr, 0, info));
        std::printf("[PASS] 6. Empty buffer rejected\n");
    }

    // 7. Buffer smaller than 128 bytes
    {
        uint8_t small[64] {};
        EdidInfo info {};
        assert(!IntelXeEDID::parseBaseBlock(small, sizeof(small), info));
        std::printf("[PASS] 7. Short buffer (<128 bytes) rejected\n");
    }

    // 8. Unknown / out-of-range manufacturer
    {
        auto b = makeSyntheticEdid(1, 4, 0x0000, 13870, 1920, 160, 1080, 31);
        EdidInfo info {};
        assert(IntelXeEDID::parseBaseBlock(b.data(), b.size(), info));
        assert(!info.manufacturerValid && std::strcmp(info.manufacturer, "???") == 0);
        std::printf("[PASS] 8. Unknown manufacturer handled (???)\n");
    }

    // 9. Invalid resolution / blanking fields (non-zero pclk, zero hActive or zero hBlank)
    {
        auto b = makeSyntheticEdid(1, 4, 0x09E5, 13870, 0, 160, 1080, 31);
        EdidInfo info {};
        assert(IntelXeEDID::parseBaseBlock(b.data(), b.size(), info));
        assert(!info.preferredTiming.valid);

        auto b2 = makeSyntheticEdid(1, 4, 0x09E5, 13870, 1920, 0, 1080, 31);
        EdidInfo info2 {};
        assert(IntelXeEDID::parseBaseBlock(b2.data(), b2.size(), info2));
        assert(!info2.preferredTiming.valid);
        std::printf("[PASS] 9. Invalid resolution/blanking DTD rejected\n");
    }

    std::printf("All 9 EDID parser tests passed.\n");
    return 0;
}
