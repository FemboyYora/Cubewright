// resources/shaders/fragment/model/night.slang (Vulkan / Slang)
// 夜晚场景：极低冷色环境光，直接光突出，高级材质近似 + 多贴图映射，轻雾。
struct PSIn {
    [[vk::location(0)]] float3 fragPos;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float2 texCoords;
    [[vk::location(3)]] float4 fragPosLightSpace;
    [[vk::location(4)]] float3 emitColor;
    [[vk::location(5)]] float3 tangent;
};

[[vk::binding(0, 1)]] Sampler2D<float4> texture_diffuse1;
[[vk::binding(1, 1)]] Sampler2D<float4> texture_specular1;
[[vk::binding(2, 1)]] Sampler2D<float4> texture_normal1;
[[vk::binding(3, 1)]] Sampler2D<float4> texture_opacity1;
[[vk::binding(4, 1)]] Sampler2D<float4> texture_ambient1;
[[vk::binding(5, 1)]] Sampler2D<float4> texture_reflection1;
[[vk::binding(6, 1)]] Sampler2D<float4> texture_roughness1;
[[vk::binding(7, 1)]] Sampler2D<float4> texture_emissive1;

#include "../../common/model_ubo.slang"
#include "lib/lighting.slang"

[shader("fragment")]
float4 main(PSIn inp) : SV_Target {
    float3 normal = normalize(inp.normal);
    float3 viewDir = normalize(U.viewPos - inp.fragPos);
    // 视差遮挡映射：先按视角偏移UV，再用偏移后的UV采样基础色/遮罩/自发光与全部材质贴图
    const float2 uv = LGP_ParallaxUV(inp.texCoords, normal, inp.tangent, viewDir);
    float4 baseSample = texture_diffuse1.Sample(uv);
    const float opacityTex = (U.matHasOpacityMap > 0.5) ? texture_opacity1.Sample(uv).r : 1.0;
    const float transAmt = clamp(max(U.matTransmission.r, max(U.matTransmission.g, U.matTransmission.b)), 0.0, 1.0);
    float alpha = baseSample.a * opacityTex * clamp(U.matOpacity, 0.0, 1.0);
    if (alpha < lerp(0.1, 0.04, transAmt)) discard;

    const float3 baseAlbedo = LGP_SrgbToLinear(baseSample.rgb) * max(U.matBaseColor, float3(0.0, 0.0, 0.0));
    const float3 emission = max(U.matEmission, float3(0.0, 0.0, 0.0)) * ((U.matHasEmissiveMap > 0.5) ? LGP_SrgbToLinear(texture_emissive1.Sample(uv).rgb) : float3(1.0, 1.0, 1.0));

    float3 color = LGP_ShadeAdvanced(baseAlbedo, normal, viewDir, inp.fragPos,
                                     inp.tangent, uv,
                                     0.22, 1.0, 0.08, float3(0.55, 0.65, 0.9)) + emission;

    float3 floorColor = baseAlbedo * float3(0.15, 0.17, 0.24);
    color = max(color, floorColor);

    float dist = length(U.viewPos - inp.fragPos);
    float fog = 1.0 - exp(-dist * 0.012);
    float3 nightFog = float3(0.02, 0.03, 0.06);
    color = lerp(color, nightFog, fog * 0.6);
    return float4(max(color, float3(0.0, 0.0, 0.0)), alpha);
}
