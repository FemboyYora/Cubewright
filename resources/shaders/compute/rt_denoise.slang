// resources/shaders/compute/rt_denoise.slang (Vulkan / Slang)
// À-Trous 边缘保留降噪（5x5 可分离高斯核 + G-buffer 法线/viewZ/albedo 引导边缘停止）。
// 绑定（layout "denoise"）：
//   0: uInput            待滤波图像
//   1: uNormalRoughness  G0 法线/粗糙度/材质ID
//   2: uViewZ            G1 线性 viewZ
//   3: uAlbedo           G3 albedo+命中掩码
//   4: gOutput           rgba32f 输出
//   5: DenoiseUBO
//   6: uAccum            原始累积图像（末遍按 uBlend 混合）

struct DenoiseUBO {
    float2 uResolution;
    float uSampleCount;
    int uFirstPass;
    int uStepSize;
    float uStrength;
    int uLastPass;
    float uBlend;
};

[[vk::binding(0, 0)]] Sampler2D<float4> uInput;
[[vk::binding(1, 0)]] Sampler2D<float4> uNormalRoughness;
[[vk::binding(2, 0)]] Sampler2D<float4> uViewZ;
[[vk::binding(3, 0)]] Sampler2D<float4> uAlbedo;
[[vk::binding(4, 0), vk::image_format("rgba32f")]] RWTexture2D<float4> gOutput;
[[vk::binding(5, 0)]] ConstantBuffer<DenoiseUBO> U;
[[vk::binding(6, 0)]] Sampler2D<float4> uAccum;

float4 DecodeNormalRoughness(float4 p) {
    const float t = p.z * 2.0 - 1.0;
    float4 r;
    r.x = p.x - p.y;
    r.y = p.x + p.y - 1.0;
    r.z = (t < 0.0) ? -1.0 : 1.0;
    r.z *= 1.0 - abs(r.x) - abs(r.y);
    r.w = abs(t);
    r.xyz = normalize(r.xyz);
    return r;
}

float KernelWeight(int dx, int dy) {
    const float wx = (dx == 0) ? 6.0 : ((abs(dx) == 1) ? 4.0 : 1.0);
    const float wy = (dy == 0) ? 6.0 : ((abs(dy) == 1) ? 4.0 : 1.0);
    return wx * wy;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    const int2 res = int2(int(U.uResolution.x), int(U.uResolution.y));
    if (tid.x >= uint(res.x) || tid.y >= uint(res.y)) return;
    const int2 p = int2(tid.xy);

    const float invSamples = (U.uFirstPass != 0) ? 1.0 / max(U.uSampleCount, 1.0) : 1.0;
    const float strength = max(U.uStrength, 0.05);

    const float3 centerRad = uInput.Load(int3(p, 0)).rgb * invSamples;
    const float3 nC = DecodeNormalRoughness(uNormalRoughness.Load(int3(p, 0))).xyz;
    const float vzC = uViewZ.Load(int3(p, 0)).r;
    const float4 albC = uAlbedo.Load(int3(p, 0));
    const float3 aC = albC.rgb;
    const float hitC = albC.a;

    const float normalPower = 48.0 / strength;
    const float depthSigma = 0.04 * strength;
    const float albedoSigma = 0.15 * strength;
    const float absViewZC = max(abs(vzC), 0.1);

    float3 sumColor = float3(0.0, 0.0, 0.0);
    float sumWeight = 0.0;

    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            const int2 q = clamp(p + int2(dx, dy) * U.uStepSize,
                                 int2(0, 0), res - 1);
            const float4 nAlb = uAlbedo.Load(int3(q, 0));
            if (nAlb.a != hitC) continue;

            const float3 radN = uInput.Load(int3(q, 0)).rgb * invSamples;
            float w = KernelWeight(dx, dy);

            if (hitC > 0.5) {
                const float3 nN = DecodeNormalRoughness(uNormalRoughness.Load(int3(q, 0))).xyz;
                const float nd = max(dot(nC, nN), 0.0);
                w *= pow(nd, normalPower);
                const float vzN = uViewZ.Load(int3(q, 0)).r;
                const float dz = abs(vzC - vzN) / max(depthSigma * absViewZC, 1e-3);
                w *= exp(-dz);
                const float da = dot(abs(aC - nAlb.rgb), float3(0.333333, 0.333333, 0.333333));
                w *= exp(-da / max(albedoSigma, 1e-3));
            } else {
                const float dl = dot(abs(centerRad - radN), float3(0.333333, 0.333333, 0.333333));
                w *= exp(-dl / max(0.5 * strength, 1e-3));
            }

            if (w <= 0.0) continue;
            sumColor += w * radN;
            sumWeight += w;
        }
    }

    const float3 filtered = (sumWeight > 1e-6) ? (sumColor / sumWeight) : centerRad;
    float3 result = filtered;
    if (U.uLastPass != 0) {
        const float3 raw = uAccum.Load(int3(p, 0)).rgb / max(U.uSampleCount, 1.0);
        result = lerp(raw, filtered, clamp(U.uBlend, 0.0, 1.0));
    }
    gOutput[p] = float4(max(result, float3(0.0, 0.0, 0.0)), 1.0);
}
