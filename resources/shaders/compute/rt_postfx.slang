// resources/shaders/compute/rt_postfx.slang (Vulkan / Slang)
// 统一后处理栈（曝光前、线性HDR空间）：景深（基于深度CoC的圆盘gather）→
// 运动模糊（运动向量/相机重投影多tap）→ 屏幕空间体积光束 → 深度雾。
// 绑定（layout "postfx"）：
//   0:场景HDR采样（累积模式需a=样本数）
//   1:深度采样（R32F：depthMode=0光栅NDC深度；depthMode=1路径追踪viewZ）
//   2:运动向量采样（RGBA16F：xy=prevUV-curUV像素位移）
//   3:输出存储图像（RGBA16F）
//   4:参数UBO

struct PostFxParams {
    float uResX;
    float uResY;
    float uNear;
    float uFar;

    int uDofEnabled;
    int uAutoFocus;
    float uFocusDistance;
    float uDofAperture;

    float uDofMaxRadius;
    int uMotionEnabled;
    float uMotionStrength;
    int uMotionSource; // 0=无1=运动纹理2=相机viewProj重投影

    int uFogEnabled;
    float uFogDensity;
    float uFogMaxOpacity;
    float uShaftIntensity;

    float uShaftDecay;
    float uShaftThreshold;
    float uExposure;
    float uFogR;

    float uFogG;
    float uFogB;
    float uSunX;
    float uSunY;

    int uUseAccum;
    int uDepthMode; // 0=NDC[0,1] 1=线性viewZ（负值在前方，天空大负值）
    float uPad0;
    float uPad1;

    float4x4 uInvViewProj;
    float4x4 uPrevViewProj;
};

[[vk::binding(0, 0)]] Sampler2D<float4> uSource;
[[vk::binding(1, 0)]] Sampler2D<float> uDepth;
[[vk::binding(2, 0)]] Sampler2D<float4> uMotion;
[[vk::binding(3, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> gOutput;
[[vk::binding(4, 0)]] ConstantBuffer<PostFxParams> P;

static const float3 kLum = float3(0.2126, 0.7152, 0.0722);

int2 Res() {
    return int2(max(int(P.uResX), 1), max(int(P.uResY), 1));
}

bool IsBad3(float3 c) {
    return isnan(c.x) || isnan(c.y) || isnan(c.z) ||
           isinf(c.x) || isinf(c.y) || isinf(c.z);
}

float3 SourceColorUV(float2 uv) {
    const float2 cuv = clamp(uv, float2(0.0005, 0.0005), float2(0.9995, 0.9995));
    const float4 s = uSource.SampleLevel(cuv, 0.0);
    float3 c = (P.uUseAccum != 0) ? (s.rgb / max(s.a, 1.0)) : s.rgb;
    if (IsBad3(c)) c = float3(0.0, 0.0, 0.0);
    return max(c, float3(0.0, 0.0, 0.0));
}

float3 SourceColorPix(int2 p) {
    const int2 r = Res();
    p = clamp(p, int2(0, 0), r - int2(1, 1));
    const float4 s = uSource.Load(int3(p, 0));
    float3 c = (P.uUseAccum != 0) ? (s.rgb / max(s.a, 1.0)) : s.rgb;
    if (IsBad3(c)) c = float3(0.0, 0.0, 0.0);
    return max(c, float3(0.0, 0.0, 0.0));
}

float DepthRawAt(int2 p) {
    const int2 r = Res();
    p = clamp(p, int2(0, 0), r - int2(1, 1));
    float d = uDepth.Load(int3(p, 0));
    return (isnan(d) || isinf(d)) ? 1.0 : d;
}

// 返回正的目标空间线性深度（单位同世界坐标）；天空约为far或更大
float LinearDepthAt(int2 p) {
    const float d = DepthRawAt(p);
    if (P.uDepthMode == 1) {
        // 路径追踪G1：命中为负viewZ；天空为-2*denoisingRange（也落在这个方向）
        return max(-d, 0.0);
    }
    const float n = max(P.uNear, 1e-4);
    const float f = max(P.uFar, n + 1e-3);
    const float dc = clamp(d, 0.0, 1.0);
    return (n * f) / max(f - dc * (f - n), 1e-4);
}

bool IsSkyDepth(float z) {
    return z >= max(P.uFar, 1.0) * 0.995;
}

// 平滑弥散圆：焦点附近保留清晰景深带，带外通过smoothstep渐进进入虚化（无硬切换）
float CocAt(float z, float focus) {
    if (P.uDofEnabled == 0 || P.uDofMaxRadius <= 0.0 || P.uDofAperture <= 0.0 || IsSkyDepth(z))
        return 0.0;
    const float f = max(focus, 0.05);
    const float relative = abs(z - f) / max(z, 0.05); // 相对景深差（近处变化更快，远处趋近1）
    const float aperture = saturate(P.uDofAperture);
    const float inFocus = lerp(0.12, 0.02, aperture); // 光圈越大，清晰景深带越窄
    const float t = saturate((relative - inFocus) / max(1.0 - inFocus, 0.05));
    const float soft = t * t * (3.0 - 2.0 * t);
    const float maxBlur = P.uDofMaxRadius * saturate(aperture * 1.6);
    return maxBlur * soft;
}

// 景深gather：每个tap按自身CoC是否柔和覆盖到中心加权，并按中心CoC大小在清晰图与模糊图间淡入淡出
// （参考Minecraft光影的平滑景深：焦点附近保留清晰，离焦后模糊逐渐显现，同时避免清晰背景污染前景）
float3 DofGather(int2 center, float focus) {
    const float zc = LinearDepthAt(center);
    const float coc = CocAt(zc, focus);
    const float3 sharp = SourceColorPix(center);
    if (P.uDofEnabled == 0 || P.uDofMaxRadius <= 0.0 || P.uDofAperture <= 0.0 || coc < 0.05)
        return sharp;

    const float maxBlur = P.uDofMaxRadius * saturate(P.uDofAperture * 1.6);
    const float mixAmt = smoothstep(0.04 * maxBlur, 0.50 * maxBlur, coc);
    if (mixAmt <= 0.0001) return sharp;

    float3 sum = sharp;
    float wsum = 1.0;
    const int TAPS = 18;
    const int2 r = Res();
    for (int i = 0; i < TAPS; ++i) {
        const float t = (float(i) + 0.5) / float(TAPS);
        const float rad = sqrt(t) * coc;
        const float ang = float(i) * 2.39996323 + 0.4;
        int2 q = center + int2(int(round(cos(ang) * rad)), int(round(sin(ang) * rad)));
        q = clamp(q, int2(0, 0), r - int2(1, 1));
        const float zq = LinearDepthAt(q);
        const float cq = CocAt(zq, focus);
        if (cq <= 0.02) continue;
        // 柔和的覆盖权重（边缘渐入而非硬阈值）加上圆盘高斯衰减，保证散景边缘平滑
        const float cover = smoothstep(rad * 0.55, rad * 0.55 + max(1.0, rad * 0.60), cq);
        const float gauss = exp(-1.6 * t);
        const float w = cover * gauss;
        if (w > 0.0001) {
            sum += SourceColorPix(q) * w;
            wsum += w;
        }
    }
    return lerp(sharp, sum / max(wsum, 1e-4), mixAmt);
}

// 像素空间运动向量（prevUV-curUV乘以分辨率）
float2 MotionPxAt(int2 p) {
    if (P.uMotionEnabled == 0 || P.uMotionStrength <= 0.0) return float2(0.0, 0.0);
    const int2 r = Res();
    p = clamp(p, int2(0, 0), r - int2(1, 1));
    if (P.uMotionSource == 1) {
        const float4 m = uMotion.Load(int3(p, 0));
        return float2(m.x, m.y);
    }
    if (P.uMotionSource == 2) {
        // 光栅/混合：用当前逆viewProj从NDC深度重建世界坐标，再投到上一帧viewProj
        const float2 res = float2(r);
        const float2 uv = (float2(p) + 0.5) / res;
        const float depthRaw = clamp(DepthRawAt(p), 0.0, 1.0);
        const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
        const float4 wc = mul(P.uInvViewProj, float4(ndc.x, ndc.y, depthRaw, 1.0));
        if (abs(wc.w) < 1e-6) return float2(0.0, 0.0);
        const float3 wp = wc.xyz / wc.w;
        const float4 pc = mul(P.uPrevViewProj, float4(wp, 1.0));
        if (pc.w <= 1e-5) return float2(0.0, 0.0);
        const float2 uvPrev = (pc.xy / pc.w) * float2(0.5, -0.5) + float2(0.5, 0.5);
        return (uvPrev - uv) * res;
    }
    return float2(0.0, 0.0);
}

// 运动模糊：沿速度向量做12tap + 逐像素抖动采样，权重高斯分布；仅小运动时复用景深结果，
// 大运动时直接用均匀抖动采样抹平离散残影（避免5tap式的多重残影拉长）
float3 ShadeWithMotion(int2 p, float focus) {
    float2 mv = MotionPxAt(p) * P.uMotionStrength;
    float len = length(mv);
    float3 dofColor = DofGather(p, focus);
    if (P.uMotionEnabled == 0 || len < 0.25) return dofColor;
    const float maxLen = 40.0;
    if (len > maxLen) mv *= maxLen / len;

    // Interleaved Gradient Noise：每像素偏移采样相位，并沿速度向量做双线性连续采样，
    // 把离散tap边带与像素台阶都抹平为连续拖影（避免多重残影拉长）
    const float ign = frac(52.9829189 * frac(0.06711056 * float(p.x) + 0.00583715 * float(p.y)));
    const int M = 16;
    const float2 res = float2(Res());
    const float2 uv0 = (float2(p) + 0.5) / res;
    float3 sum = float3(0.0, 0.0, 0.0);
    float wsum = 0.0;
    for (int i = 0; i < M; ++i) {
        const float u = (float(i) + ign) / float(M); // [0,1)
        const float t = u - 0.5;
        const float2 uvSample = uv0 + mv * t / res;  // mv为像素位移，bilinear连续采样
        const float w = exp(-2.0 * t * t); // 快门中心权重大，两端柔和淡出
        sum += SourceColorUV(uvSample) * w;
        wsum += w;
    }
    const float3 mb = sum / max(wsum, 1e-4);
    // 小运动时保留景深；中高运动时平滑过渡到连续拖影结果
    const float motionMix = smoothstep(0.25, 1.5, len);
    return lerp(dofColor, mb, motionMix);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    const int2 p = int2(tid.xy);
    const int2 res = Res();
    if (p.x >= res.x || p.y >= res.y) return;

    // 自动对焦：取画面中心及周围四个点有效深度的平均值，避免准星跨过物体边缘时焦点突然跳变
    float focus = max(P.uFocusDistance, 0.1);
    if (P.uDofEnabled != 0 && P.uAutoFocus != 0) {
        const int2 cp = res / 2;
        const int2 d = int2(max(res.x / 28, 1), max(res.y / 28, 1));
        const int2 pts[5] = { cp, cp + int2(d.x, 0), cp - int2(d.x, 0), cp + int2(0, d.y), cp - int2(0, d.y) };
        float sum = 0.0;
        int cnt = 0;
        for (int k = 0; k < 5; ++k) {
            const float zk = LinearDepthAt(clamp(pts[k], int2(0, 0), res - int2(1, 1)));
            if (!IsSkyDepth(zk) && zk > 0.05) { sum += zk; ++cnt; }
        }
        if (cnt > 0) focus = sum / float(cnt);
    }

    float3 color = ShadeWithMotion(p, focus);

    if (P.uFogEnabled != 0 && P.uFogDensity > 0.0 && P.uFogMaxOpacity > 0.0) {
        const float z = LinearDepthAt(p);
        if (!IsSkyDepth(z)) {
            const float fogT = 1.0 - exp(-max(z, 0.0) * P.uFogDensity);
            const float amount = saturate(fogT * P.uFogMaxOpacity);
            color = lerp(color, float3(P.uFogR, P.uFogG, P.uFogB), amount);
        }
    }

    if (IsBad3(color)) color = float3(0.0, 0.0, 0.0);
    color = clamp(color, float3(0.0, 0.0, 0.0), float3(65504.0, 65504.0, 65504.0));
    gOutput[p] = float4(color, 1.0);
}
