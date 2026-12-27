// resources/shaders/compute/rt_nrd_composite.slang (Vulkan / Slang)
// NRD合成：解码diffuse/specular YCoCg辐射度 → 按降噪强度与原始1 spp输入混合 →
// 乘回解调albedo → 叠加自发光/天空 → 输出线性HDR辐射度。
// 绑定（layout "nrdcomp"）：
//   0 uDiffuse 1 uSpecular 2 uEmission 3 gOutput 4 uAlbedo 5 uRawDiffuse 6 uRawSpecular 7 UBO
//   8 uAccum(路径追踪渐进累积缓冲: rgb=辐射度和, a=样本数)
// emission.a命中标记：0=天空/未命中，0.5=不透明命中，1.0=透射材质（玻璃/亚克力）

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
[[vk::binding(8, 0)]] Sampler2D<float4> uAccum;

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
    if (emission.a < 0.25) {
        color = max(emission.rgb, float3(0.0, 0.0, 0.0));
    } else if (emission.a > 0.75) {
        // 透射材质（玻璃/亚克力）：REBLUR镜面降噪假设不透明表面反射，折射透射的背景细节
        // 会被当作噪声/重影揉糊；此类像素直接输出路径追踪渐进累积结果（已收敛的完整辐射度）。
        const float4 acc = uAccum.Load(int3(p, 0));
        color = max(acc.rgb / max(acc.a, 1.0), float3(0.0, 0.0, 0.0));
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
