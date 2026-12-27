// resources/shaders/fragment/rt_display.slang (Vulkan / Slang)
// 统一呈现/色调链：读取后处理后的线性HDR场景（光栅/混合/路径追踪共用）→ 镜头眩光 →
// 叠加Bloom（已在曝光空间阈值提取）→ 曝光 → 色调映射 → 精确sRGB编码 → 色彩调校 →
// 暗角/胶片颗粒 → 抖动输出。色散在当前帧HDR采样时完成。
struct DisplayParams {
    float uExposure;
    int   uUseAccum;
    int   uToneMap;
    float uSaturation;
    float uContrast;
    float uBloomIntensity;
    int   uBloomEnabled;
    int   uLensEnabled;
    float uVignette;
    float uChromaticAberration;
    float uFilmGrain;
    float uFlareIntensity;
    float uTime;
    float uAspect;
    float uSunX;
    float uSunY;
    float uSunVisibility;
    float uShaftIntensity;
    float uShaftDecay;
    float uPad0;
    float uPad1;
    float uPad2;
};

[[vk::push_constant]] ConstantBuffer<DisplayParams> PC;

struct PSIn {
    float4 svPos : SV_Position;
    [[vk::location(0)]] float2 texCoords;
};

// 0:场景HDR图像（累积模式a=样本数；否则直接线性HDR）1:Bloom图像（1/4分辨率，线性采样）
[[vk::binding(0, 0)]] Sampler2D<float4> uScene;
[[vk::binding(1, 0)]] Sampler2D<float4> uBloom;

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

float3 SampleHdrUV(float2 uv) {
    const float4 s = uScene.SampleLevel(clamp(uv, float2(0.0005, 0.0005), float2(0.9995, 0.9995)), 0.0);
    return (PC.uUseAccum != 0) ? (s.rgb / max(s.a, 1.0)) : s.rgb;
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
    uint w = 0, h = 0;
    uScene.GetDimensions(w, h);
    const float2 res = float2(max(w, 1u), max(h, 1u));
    const float2 uv = (float2(p) + 0.5) / res;

    float3 hdr;
    if (PC.uLensEnabled != 0 && PC.uChromaticAberration > 0.0001) {
        // 色散：按径向距离做R/B通道微偏移（边缘更明显）
        const float2 centered = uv - float2(0.5, 0.5);
        const float2 off = centered * PC.uChromaticAberration * 0.012;
        const float3 cr = SampleHdrUV(uv + off);
        const float3 cg = SampleHdrUV(uv);
        const float3 cb = SampleHdrUV(uv - off);
        hdr = float3(cr.r, cg.g, cb.b);
    } else {
        const float4 src = uScene.Load(int3(p, 0));
        const float samples = max(src.a, 1.0);
        hdr = (PC.uUseAccum != 0) ? (src.rgb / samples) : src.rgb;
    }
    hdr = max(hdr, float3(0.0, 0.0, 0.0));

    // Bloom已在曝光空间做阈值与加权平均，此处按强度叠加到HDR（随后再统一乘曝光）
    if (PC.uBloomEnabled != 0) {
        hdr += max(uBloom.Sample(uv).rgb, float3(0.0, 0.0, 0.0)) * max(PC.uBloomIntensity, 0.0);

        // 体积光束（God Rays）：仅在太阳可见时，用已阈值+模糊的Bloom亮部向太阳位置做径向累积，
        // 避免直接采样未模糊场景产生的多重残影；太阳移出/背对画面时平滑淡出关闭
        if (PC.uShaftIntensity > 0.001 && PC.uSunVisibility > 0.001) {
            const int N = 20;
            const float2 sunUV = float2(PC.uSunX, PC.uSunY);
            const float2 duv = (sunUV - uv) / float(N);
            float3 shaft = float3(0.0, 0.0, 0.0);
            float illum = 1.0;
            for (int i = 1; i <= N; ++i) {
                const float2 suv = uv + duv * float(i);
                if (suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0) {
                    shaft += max(uBloom.Sample(suv).rgb, float3(0.0, 0.0, 0.0)) * illum;
                }
                illum *= PC.uShaftDecay;
            }
            // Bloom已是曝光空间数据，除以曝光后在显示阶段统一乘曝光，保持亮度语义一致
            const float invExposure = 1.0 / max(PC.uExposure, 1e-4);
            hdr += shaft * (PC.uShaftIntensity / float(N) * invExposure * PC.uSunVisibility);
        }

        // 镜头眩光/鬼影：把Bloom高光沿屏幕中心镜像成几个不同缩放的彩色光斑
        if (PC.uLensEnabled != 0 && PC.uFlareIntensity > 0.0001) {
            float3 flare = float3(0.0, 0.0, 0.0);
            for (int i = 0; i < 3; ++i) {
                const float scale = 0.55 + 0.6 * float(i);
                const float2 guv = float2(0.5, 0.5) + (float2(0.5, 0.5) - uv) * scale;
                if (guv.x > 0.0 && guv.x < 1.0 && guv.y > 0.0 && guv.y < 1.0) {
                    const float3 g = max(uBloom.Sample(guv).rgb, float3(0.0, 0.0, 0.0));
                    float3 tint = float3(1.0, 0.55, 0.25);
                    if (i == 1) tint = float3(0.35, 0.75, 1.0);
                    else if (i == 2) tint = float3(0.75, 0.45, 1.0);
                    flare += g * tint / float(i + 1);
                }
            }
            hdr += flare * PC.uFlareIntensity;
        }
    }

    float3 col = ToneMap(max(hdr, float3(0.0, 0.0, 0.0)) * max(PC.uExposure, 1e-4), PC.uToneMap);
    col = LinearToSrgb(col);

    // 色彩调校（感知sRGB域）：
    // 1)饱和度：围绕Rec.709亮度缩放色度，抵消ACES高光向白漂移、让草地/布料/发色恢复浓度；
    // 2)对比度：围绕中灰0.5拉伸，压暗阴影并提亮高光，改善整体发灰/惨白感。
    const float3 LUM709 = float3(0.2126, 0.7152, 0.0722);
    const float luma = dot(col, LUM709);
    col = lerp(float3(luma, luma, luma), col, PC.uSaturation);
    col = (col - 0.5) * PC.uContrast + 0.5;
    col = clamp(col, 0.0, 1.0);

    if (PC.uLensEnabled != 0) {
        // 暗角：屏幕四角压暗（径向二次衰减）
        if (PC.uVignette > 0.0001) {
            const float aspect = max(PC.uAspect, 0.1);
            const float2 q = (uv - float2(0.5, 0.5)) * float2(aspect, 1.0);
            const float maxR = 0.5 * length(float2(aspect, 1.0));
            const float radial = saturate(length(q) / max(maxR, 1e-4));
            col *= 1.0 - PC.uVignette * radial * radial;
        }
        // 胶片颗粒：按像素+时间哈希生成亮度噪声，暗部更明显
        if (PC.uFilmGrain > 0.0001) {
            uint hsh = uint(p.x) * 374761393u + uint(p.y) * 668265263u
                     + uint(PC.uTime * 24.0) * 362437u;
            hsh = (hsh ^ (hsh >> 13)) * 1274126177u;
            hsh ^= (hsh >> 16);
            const float n = float(hsh & 16777215u) / 16777216.0;
            const float lumaG = dot(col, LUM709);
            col += (n - 0.5) * PC.uFilmGrain * (0.35 + 0.65 * (1.0 - lumaG));
        }
        col = clamp(col, 0.0, 1.0);
    }

    col += (Bayer4x4(p) - 0.5) / 255.0;
    return float4(clamp(col, 0.0, 1.0), 1.0);
}
