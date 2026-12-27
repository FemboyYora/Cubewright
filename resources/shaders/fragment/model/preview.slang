// resources/shaders/fragment/model/preview.slang (Vulkan / Slang)
// 详情预览着色器：复用统一PBR/高级材质与全部MTL贴图映射（map_Kd/Ks/Bump/d/Ka/refl/Pr/Ke），
// 使用固定预览环境光+主补光，输出经简单色调映射与sRGB编码，供ImGui预览窗口直接显示。
struct PSIn {
    [[vk::location(0)]] float3 fragPos;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float2 texCoords;
    [[vk::location(3)]] float3 emitColor;
    [[vk::location(4)]] float3 tangent;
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
    const float2 uv = LGP_ParallaxUV(inp.texCoords, normal, inp.tangent, viewDir);
    float4 baseSample = texture_diffuse1.Sample(uv);
    const float opacityTex = (U.matHasOpacityMap > 0.5) ? texture_opacity1.Sample(uv).r : 1.0;
    const float transAmt = clamp(max(U.matTransmission.r, max(U.matTransmission.g, U.matTransmission.b)), 0.0, 1.0);
    float alpha = baseSample.a * opacityTex * clamp(U.matOpacity, 0.0, 1.0);
    if (alpha < lerp(0.1, 0.04, transAmt)) discard;

    const float3 baseAlbedo = LGP_SrgbToLinear(baseSample.rgb) * max(U.matBaseColor, float3(0.0, 0.0, 0.0));
    const float3 emission = max(U.matEmission, float3(0.0, 0.0, 0.0))
                          * ((U.matHasEmissiveMap > 0.5) ? LGP_SrgbToLinear(texture_emissive1.Sample(uv).rgb) : float3(1.0, 1.0, 1.0));

    // 预览环境：环境光+主方向补光（无场景灯光时也能看清颜色、纹理与材质）
    float3 color = LGP_ShadeAdvanced(baseAlbedo, normal, viewDir, inp.fragPos,
                                     inp.tangent, uv,
                                     0.62, 1.0, 1.0, float3(0.92, 0.96, 1.0)) + emission;
    const float3 keyDir = normalize(float3(-0.45, 0.72, 0.52));
    const float ndl = max(dot(normal, keyDir), 0.0);
    const float metal = clamp(U.matMetallic, 0.0, 1.0);
    color += baseAlbedo * (ndl * 0.55 * (1.0 - 0.85 * metal));

    // 预览目标直接由ImGui显示：做曝光压缩与sRGB编码
    color = max(color, float3(0.0, 0.0, 0.0));
    color = color / (1.0 + color * 0.35);
    color = pow(saturate(color), float3(1.0 / 2.2, 1.0 / 2.2, 1.0 / 2.2));
    return float4(color, alpha);
}
