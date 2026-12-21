// resources/shaders/compute/rt_nrd_composite.slang (Vulkan / Slang)
// NRD 合成：解码 diffuse/specular YCoCg 辐射度 → 按降噪强度与原始 1 spp 输入混合 →
// 乘回解调 albedo → 叠加自发光/天空 → 输出线性 HDR 辐射度。
// 绑定（layout "nrdcomp"）：
//   0 uDiffuse 1 uSpecular 2 uEmission 3 gOutput 4 uAlbedo 5 uRawDiffuse 6 uRawSpecular 7 UBO

struct CompositeParams {
    float4 uBlend;
};

[[vk::binding(0, 0)]] Sampler2D<float4> uDiffuse;
[[vk::binding(1, 0)]] Sampler2D<float4> uSpecular;
[[vk::binding(2, 0)]] Sampler2D<float4> uEmission;
[[vk::binding(3, 0), vk::image_format("rgba32f")]] RWTexture2D<float4> gOutput;
[[vk::binding(4, 0)]] Sampler2D<float4> uAlbedo;
[[vk::binding(5, 0)]] Sampler2D<float4> uRawDiffuse;
[[vk::binding(6, 0)]] Sampler2D<float4> uRawSpecular;
[[vk::binding(7, 0)]] ConstantBuffer<CompositeParams> U;

static const float ALBEDO_DEMOD_MIN = 0.0625;

float3 YCoCgToLinear(float3 c) {
    const float t = c.x - c.z;
    return max(float3(t + c.y, c.x + c.z, t - c.y), float3(0.0, 0.0, 0.0));
}

bool IsBadScalar2(float x) { return isnan(x) || isinf(x); }

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    const int2 p = int2(tid.xy);
    uint gw = 0, gh = 0;
    gOutput.GetDimensions(gw, gh);
    if (tid.x >= gw || tid.y >= gh) return;

    const float4 emission = uEmission.Load(int3(p, 0));
    float3 color;
    if (emission.a < 0.5) {
        color = max(emission.rgb, float3(0.0, 0.0, 0.0));
    } else {
        const float4 diff = uDiffuse.Load(int3(p, 0));
        const float4 spec = uSpecular.Load(int3(p, 0));
        const float4 rawDiff = uRawDiffuse.Load(int3(p, 0));
        const float4 rawSpec = uRawSpecular.Load(int3(p, 0));
        const float4 albedoHit = uAlbedo.Load(int3(p, 0));
        const float3 demod = max(albedoHit.rgb, float3(ALBEDO_DEMOD_MIN, ALBEDO_DEMOD_MIN, ALBEDO_DEMOD_MIN));
        const float s = clamp(U.uBlend.x, 0.0, 1.0);
        const float3 diffLin = lerp(YCoCgToLinear(rawDiff.rgb), YCoCgToLinear(diff.rgb), s);
        const float3 specLin = lerp(YCoCgToLinear(rawSpec.rgb), YCoCgToLinear(spec.rgb), s);
        color = diffLin * demod + specLin + max(emission.rgb, float3(0.0, 0.0, 0.0));
    }
    if (IsBadScalar2(color.x) || IsBadScalar2(color.y) || IsBadScalar2(color.z))
        color = float3(0.0, 0.0, 0.0);
    gOutput[p] = float4(max(color, float3(0.0, 0.0, 0.0)), 1.0);
}
