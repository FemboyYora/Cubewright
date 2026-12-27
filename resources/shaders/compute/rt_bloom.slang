// resources/shaders/compute/rt_bloom.slang (Vulkan / Slang)
// 后处理Bloom第一阶段：在1/4分辨率上做曝光空间阈值提取+圆盘多tap高斯加权模糊，
// 输出供统一显示着色器双线性放大后与场景HDR叠加。
// 绑定（layout "bloom"）：
//   0:场景HDR源图像（RGBA16F/RGBA32F/RGBA8均可采样）
//   1: Bloom输出存储图像（RGBA16F，1/4分辨率）
//   2: Bloom参数UBO { uSourceSize, uOutputSize, uThreshold, uRadius, uExposure, pad }

struct BloomParams {
    float2 uSourceSize;
    float2 uOutputSize;
    float uThreshold;
    float uRadius;
    float uExposure;
    float uPad;
};

[[vk::binding(0, 0)]] Sampler2D<float4> uSource;
[[vk::binding(1, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> gBloom;
[[vk::binding(2, 0)]] ConstantBuffer<BloomParams> P;

float3 ThresholdColor(float3 c) {
    c = max(c, float3(0.0, 0.0, 0.0)) * P.uExposure;
    const float br = max(c.r, max(c.g, c.b));
    const float knee = 0.2;
    float soft = clamp(br - P.uThreshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 1e-4);
    const float contrib = max(soft, br - P.uThreshold) / max(br, 1e-4);
    return c * contrib;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    const int2 outPix = int2(tid.xy);
    const int2 outSize = int2(P.uOutputSize);
    if (outPix.x >= outSize.x || outPix.y >= outSize.y) return;

    const float2 uv = (float2(outPix) + 0.5) / max(P.uOutputSize, float2(1.0, 1.0));
    const float2 invSrc = 1.0 / max(P.uSourceSize, float2(1.0, 1.0));

    float3 sum = float3(0.0, 0.0, 0.0);
    float wsum = 0.0;

    // 4个基础采样覆盖1/4分辨率像素对应的4x4源像素足迹，减少高光闪烁
    for (int i = 0; i < 4; ++i) {
        const float2 off = float2(float(i & 1) - 0.5, float((i >> 1) & 1) - 0.5) * 2.0;
        const float3 c = ThresholdColor(uSource.SampleLevel(uv + off * invSrc, 0.0).rgb);
        sum += c;
        wsum += 1.0;
    }

    // 32个黄金角螺旋采样形成柔和光晕（半径按全分辨率像素计）
    for (int i = 0; i < 32; ++i) {
        const float t = (float(i) + 0.5) / 32.0;
        const float r = sqrt(t);
        const float a = float(i) * 2.39996323;
        const float2 off = float2(cos(a), sin(a)) * (r * P.uRadius);
        const float w = exp(-1.8 * t);
        const float3 c = ThresholdColor(uSource.SampleLevel(uv + off * invSrc, 0.0).rgb);
        sum += c * w;
        wsum += w;
    }

    gBloom[outPix] = float4(sum / max(wsum, 1e-4), 1.0);
}
