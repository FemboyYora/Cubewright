// resources/shaders/fragment/model/generic.slang (Vulkan / Slang)
struct PSIn {
    [[vk::location(0)]] float3 fragPos;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float2 texCoords;
    [[vk::location(3)]] float4 fragPosLightSpace;
    [[vk::location(4)]] float3 emitColor;
};

[[vk::binding(0, 1)]] Sampler2D<float4> texture_diffuse1;

#include "../../common/model_ubo.slang"
#include "lib/lighting.slang"

[shader("fragment")]
float4 main(PSIn inp) : SV_Target {
    float4 texColor = texture_diffuse1.Sample(inp.texCoords);
    if (texColor.a < 0.1) discard;

    float3 normal = normalize(inp.normal);
    float3 viewDir = normalize(U.viewPos - inp.fragPos);

    // 通用场景：中性环境光与曝光
    float3 color = LGP_ComputeLighting(texColor.rgb, normal, viewDir, inp.fragPos,
                                       inp.emitColor, 0.25, 0.45, 32.0);
    return float4(clamp(color, 0.0, 1.0), texColor.a);
}
