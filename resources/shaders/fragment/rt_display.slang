// resources/shaders/fragment/rt_display.slang (Vulkan / Slang)
// 路径追踪结果显示：读取累积/合成后的线性 HDR 辐射度 → 曝光 → 色调映射 → 精确 sRGB OETF →
// 色彩调校（饱和度/对比度）→ 抖动。
struct DisplayParams {
    float uExposure;
    int   uUseAccum;
    int   uToneMap;
    float uSaturation;
    float uContrast;
    float uPad0;
    float uPad1;
    float uPad2;
};

[[vk::push_constant]] ConstantBuffer<DisplayParams> PC;

struct PSIn {
    float4 svPos : SV_Position;
    [[vk::location(0)]] float2 texCoords;
};

[[vk::binding(0, 0)]] Sampler2D<float4> uAccum;

float3 ACESFilm(float3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

float3 ToneMap(float3 x, int mode) {
    if (mode == 1) return x / (1.0 + x);
    if (mode == 2) return clamp(x, 0.0, 1.0);
    return ACESFilm(x);
}

float3 LinearToSrgb(float3 c) {
    c = clamp(c, 0.0, 1.0);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, float3(1.0 / 2.4, 1.0 / 2.4, 1.0 / 2.4)) - 0.055;
    return lerp(lo, hi, step(float3(0.0031308, 0.0031308, 0.0031308), c));
}

static const int kDisplayBayer[16] = {
     0,  8,  2, 10,
    12,  4, 14,  6,
     3, 11,  1,  9,
    15, 7, 13,  5
};

float Bayer4x4(int2 p) {
    return (float(kDisplayBayer[(p.y & 3) * 4 + (p.x & 3)]) + 0.5) / 16.0;
}

[shader("fragment")]
float4 main(PSIn inp) : SV_Target {
    const int2 p = int2(inp.svPos.xy);
    const float4 acc = uAccum.Load(int3(p, 0));
    const float samples = max(acc.a, 1.0);
    const float3 hdr = (PC.uUseAccum != 0) ? (acc.rgb / samples) : acc.rgb;

    float3 col = ToneMap(max(hdr, float3(0.0, 0.0, 0.0)) * PC.uExposure, PC.uToneMap);
    col = LinearToSrgb(col);

    // 色彩调校（感知 sRGB 域）：
    // 1) 饱和度：围绕 Rec.709 亮度缩放色度，抵消 ACES 高光向白漂移、让草地/布料/发色恢复浓度；
    // 2) 对比度：围绕中灰 0.5 拉伸，压暗阴影并提亮高光，改善整体发灰/惨白感。
    const float3 LUM709 = float3(0.2126, 0.7152, 0.0722);
    const float luma = dot(col, LUM709);
    col = lerp(float3(luma, luma, luma), col, PC.uSaturation);
    col = (col - 0.5) * PC.uContrast + 0.5;
    col = clamp(col, 0.0, 1.0);

    col += (Bayer4x4(p) - 0.5) / 255.0;
    return float4(clamp(col, 0.0, 1.0), 1.0);
}
