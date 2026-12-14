#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "IntelXeMTLDriver/IntelXeGen12Isa.hpp"
#include "IntelXeMTLDriver/IntelXeMslFrontend.hpp"
#include "IntelXeMTLDriver/IntelXeShaderCompiler.hpp"
#include "IntelXeMTLDriver/IntelXeShaderIR.hpp"

using namespace IntelXe::Gen12;

static bool containsOpcode(const std::vector<uint32_t> &isa, uint32_t targetOp) {
    for (size_t i = 0; i + 3U < isa.size(); i += 4U) {
        if (decodeEuOpcode(&isa[i]) == targetOp) {
            return true;
        }
    }
    return false;
}

static void testMslVertexMatrixShader() {
    const std::string src = R"MSL(
        #include <metal_stdlib>
        using namespace metal;
        struct VertexIn {
            float4 pos [[attribute(0)]];
            float2 uv  [[attribute(1)]];
        };
        struct VertexOut {
            float4 position [[position]];
            float2 uv;
        };
        struct Uniforms {
            float4x4 mvp;
        };
        vertex VertexOut my_vs(VertexIn in [[stage_in]],
                               constant Uniforms &u [[buffer(1)]]) {
            VertexOut out;
            out.position = u.mvp * in.pos;
            out.uv = in.uv;
            return out;
        }
    )MSL";

    const auto entries = listMslEntryPoints(src);
    assert(entries.size() == 1U);
    assert(entries[0].name == "my_vs");
    assert(entries[0].stage == ShaderStage::Vertex);

    IrFunction ir = compileMslToIr(src, "my_vs");
    assert(ir.valid);
    assert(ir.stage == ShaderStage::Vertex);
    assert(ir.vertexInputCount == 2U);
    assert(ir.varyingCount == 1U);
    assert(ir.pushConstantDwords >= 16U);

    const IsaLoweringResult isa = compileIrToGen12Isa(ir);
    assert(isa.valid);
    assert(isa.dispatchWidth == 8U);
    assert(isa.instructions.size() >= 16U);
    assert((isa.instructions.size() % 4U) == 0U);
    assert(containsOpcode(isa.instructions, kEuOpMul));
    assert(containsOpcode(isa.instructions, kEuOpAdd));
    assert(containsOpcode(isa.instructions, kEuOpSync)); // SWSB sync after uniform DC1 load
    assert(decodeEuSendEot(&isa.instructions[isa.instructions.size() - 4U]));
}

static void testMslFragmentTexturedAndMath() {
    const std::string src = R"MSL(
        using namespace metal;
        struct FragIn {
            float4 position [[position]];
            float2 uv;
        };
        fragment float4 my_fs(FragIn in [[stage_in]],
                              texture2d<float> tex [[texture(0)]],
                              sampler smp [[sampler(0)]]) {
            float4 c = tex.sample(smp, in.uv);
            float lum = dot(c.rgb, float3(0.299f, 0.587f, 0.114f));
            float3 tint = mix(c.rgb, float3(lum, lum, lum), 0.5f);
            float3 clamped = clamp(tint, 0.0f, 1.0f);
            if (lum > 0.5f) {
                clamped = clamped * 1.1f;
            }
            return float4(clamped, c.a);
        }
    )MSL";

    IrFunction ir = compileMslToIr(src, "my_fs");
    assert(ir.valid);
    assert(ir.stage == ShaderStage::Fragment);
    assert(ir.usesSampler);

    const IsaLoweringResult isa = compileIrToGen12Isa(ir);
    assert(isa.valid);
    assert(isa.dispatchWidth == 16U);
    assert(isa.samplerCount >= 1U);
    assert(containsOpcode(isa.instructions, kEuOpSend));
    assert(containsOpcode(isa.instructions, kEuOpSync)); // SWSB wait for sampler SBID
    assert(containsOpcode(isa.instructions, kEuOpCmp));
    assert(containsOpcode(isa.instructions, kEuOpSel));
    assert(decodeEuSendEot(&isa.instructions[isa.instructions.size() - 4U]));
}

static void testMslComputeKernelWithLoop() {
    const std::string src = R"MSL(
        using namespace metal;
        kernel void vec_scale_add(device const float *a [[buffer(0)]],
                                  device float *out [[buffer(1)]],
                                  uint gid [[thread_position_in_grid]]) {
            float acc = a[gid];
            for (int i = 0; i < 4; i++) {
                acc += 0.25f;
            }
            out[gid] = sqrt(acc);
        }
    )MSL";

    const auto entries = listMslEntryPoints(src);
    assert(entries.size() == 1U);
    assert(entries[0].name == "vec_scale_add");
    assert(entries[0].stage == ShaderStage::Compute);

    std::string err;
    const CompiledGen12Shader compiled = compileMslSourceToGen12Isa(
        src, "vec_scale_add", ShaderStage::Compute, &err);
    assert(err.empty());
    assert(compiled.dispatchWidth == 8U);
    assert(!compiled.euInstructions.empty());
    assert(containsOpcode(compiled.euInstructions, kEuOpMath)); // sqrt
    assert(containsOpcode(compiled.euInstructions, kEuOpSend)); // DC1 load/store + TS EOT
    assert(decodeEuSendEot(&compiled.euInstructions[compiled.euInstructions.size() - 4U]));
}

static void testSurfaceAndSamplerStateBuilders() {
    const RenderSurfaceState bgra = buildRenderSurfaceStateBGRA8(0x12340000ULL, 1920U, 1080U, 7680U);
    assert(bgra.dw[8] == 0x12340000U);
    assert(bgra.dw[9] == 0U);
    assert((bgra.dw[2] & 0x3FFFU) == 1919U);
    assert(((bgra.dw[2] >> 16U) & 0x3FFFU) == 1079U);

    const RenderSurfaceState rawBuf = buildBufferSurfaceState(0x20000000ULL, 65536U);
    assert((rawBuf.dw[0] >> 29U) == 4U); // SURFTYPE_BUFFER
    assert(rawBuf.dw[8] == 0x20000000U);

    const SamplerState smp = buildSamplerState(
        SamplerFilter::Linear, SamplerFilter::Linear,
        SamplerAddressMode::Wrap, SamplerAddressMode::Clamp);
    assert(((smp.dw[0] >> 14U) & 7U) == 1U);
    assert(((smp.dw[0] >> 17U) & 7U) == 1U);
    assert(((smp.dw[3] >> 6U) & 7U) == 0U);
    assert(((smp.dw[3] >> 3U) & 7U) == 2U);
}

int main() {
    testMslVertexMatrixShader();
    testMslFragmentTexturedAndMath();
    testMslComputeKernelWithLoop();
    testSurfaceAndSamplerStateBuilders();
    std::puts("[PASS] Gen12 Shader IR, MSL frontend, EU ISA, SWSB & state builder tests");
    return 0;
}
