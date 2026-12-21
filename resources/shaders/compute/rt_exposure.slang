// resources/shaders/compute/rt_exposure.slang (Vulkan / Slang)
// 自动曝光亮度采样：把最终呈现用的 HDR 图像均匀下采样到 64x64 个样本，写入 log2 亮度 SSBO。
// 绑定（layout "exposure"）：
//   0: 最终呈现图像（RGBA32F）
//   1: 64x64 个 log2 亮度样本 SSBO（主机可见）
//   2: UBO { uScale, uWidth, uHeight, uPad }

struct ExposureParams {
    float uScale;
    float uWidth;
    float uHeight;
    float uPad;
};

[[vk::binding(0, 0)]] Sampler2D<float4> uInput;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> gLogLum;
[[vk::binding(2, 0)]] ConstantBuffer<ExposureParams> P;

static const int GRID = 64;
static const float3 LUMA = float3(0.2126, 0.7152, 0.0722);

bool IsBadScalar(float x) { return isnan(x) || isinf(x); }

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    const int2 gid = int2(tid.xy);
    if (gid.x >= GRID || gid.y >= GRID) return;

    const int2 size = int2(int(P.uWidth), int(P.uHeight));
    const int2 pix = clamp(
        int2((float2(gid) + 0.5) / float(GRID) * float2(size)),
        int2(0, 0), max(size - 1, int2(0, 0)));
    const float3 c = uInput.Load(int3(pix, 0)).rgb * P.uScale;
    float3 cc = c;
    if (IsBadScalar(c.x) || IsBadScalar(c.y) || IsBadScalar(c.z)) cc = float3(0.0, 0.0, 0.0);
    cc = max(cc, float3(0.0, 0.0, 0.0));
    const float lum = dot(cc, LUMA);
    gLogLum[gid.y * GRID + gid.x] = log2(clamp(lum, 1e-4, 1024.0));
}
