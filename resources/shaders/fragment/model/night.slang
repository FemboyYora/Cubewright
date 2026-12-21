// resources/shaders/fragment/model/night.slang (Vulkan / Slang)
// 夜晚场景：极低冷色环境光，直接光（点光/聚光/面光）突出，轻雾。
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

    // 夜晚：环境压低并染成冷蓝，直接光完整保留（玩家放置的光源会很明显）
    float3 color = LGP_ComputeLightingEx(
        texColor.rgb, normal, viewDir, inp.fragPos,
        inp.emitColor,
        0.22,
        0.55,
        48.0,
        0.08,
        float3(0.55, 0.65, 0.9)
    );

    // 暗部兜底：背光面至少保留纹理本色的冷蓝灰
    float3 floorColor = texColor.rgb * float3(0.15, 0.17, 0.24);
    color = max(color, floorColor);

    // 夜雾：远处融入深蓝夜色
    float dist = length(U.viewPos - inp.fragPos);
    float fog = 1.0 - exp(-dist * 0.012);
    float3 nightFog = float3(0.02, 0.03, 0.06);
    color = lerp(color, nightFog, fog * 0.6);

    return float4(clamp(color, 0.0, 1.0), texColor.a);
}
