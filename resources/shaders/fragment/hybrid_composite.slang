// resources/shaders/fragment/hybrid_composite.slang (Vulkan / Slang)
// 单次光线追踪 + 混合渲染的合成 pass：光栅化颜色 × 光追阴影可见度 × AO。
struct HybridParams {
    float uShadowStrength;
    float uAOStrength;
};

[[vk::push_constant]] ConstantBuffer<HybridParams> PC;

struct PSIn {
    [[vk::location(0)]] float2 texCoords;
};

[[vk::binding(0, 0)]] Sampler2D<float4> uScene;
[[vk::binding(1, 0)]] Sampler2D<float4> uOcclusion;

[shader("fragment")]
float4 main(PSIn inp) : SV_Target {
    float3 scene = uScene.Sample(inp.texCoords).rgb;
    float4 occ = uOcclusion.Sample(inp.texCoords);

    float hit = occ.b;
    float shadow = lerp(1.0, occ.r, hit * PC.uShadowStrength);
    float ao = lerp(1.0, occ.g, hit * PC.uAOStrength);

    shadow = max(shadow, 0.55);
    ao = max(ao, 0.55);

    return float4(scene * shadow * ao, 1.0);
}
