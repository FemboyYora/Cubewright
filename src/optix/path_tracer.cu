// optix_core/shaders/path_tracer.cu
// ---------------------------------------------------------------------------
// Cubewright 渐进式路径追踪器（OptiX 设备代码）。
//
// 从 rt_path_trace.glsl 逐段移植：两级 BVH 遍历交给 optixTrace（RT Core 硬件加速），
// 其余路径积分逻辑（NEE + 混合 BSDF 采样 + Russian Roulette + HDR 累积）保持一致。
//
// Payload 约定（8 x 32-bit）：
//   p0 = t（float 位模式）；p1/p2/p3 = 世界法线 xyz（各 float 位模式）
//   p4 = UV.x；p5 = UV.y；p6 = 材质索引；p7 = 未用
// 阴影射线复用同一 SBT，但用 OPTIX_RAY_FLAG_TERMINATE_ON_FIRST_HIT 且只在 anyhit 置 p0=1。
// ---------------------------------------------------------------------------
#include "pt_common.h"

// LaunchParams 必须声明为 __constant__（OptiX 要求），由 optixLaunch 的 params 参数自动填充。
extern "C" {
    __constant__ LaunchParams gParams;
}

// ---------------- DeviceMaterial 采样辅助 ----------------
// 按层索引取对应 texture object 并采样（每层独立 object，层索引不再误当 LOD）
__device__ __forceinline__ float4 SampleTexture(unsigned int layer, float2 uv)
{
    if (gParams.textures == nullptr || layer >= unsigned(gParams.textureLayerCount))
        return make_float4(1.0f, 1.0f, 1.0f, 1.0f); // 越界回退白色
    return tex2D<float4>(gParams.textures[layer], uv.x, uv.y);
}

__device__ __forceinline__ float3 MaterialAlbedo(const DeviceMaterial& m, float2 uv)
{
    if (m.diffuseTexture != 0u) {
        const float4 tex = SampleTexture(m.diffuseTexture, uv);
        return maxf3(make_float3(tex.x, tex.y, tex.z), 0.0f);
    }
    return maxf3(make_float3(m.diffuse[0], m.diffuse[1], m.diffuse[2]), 0.0f);
}

__device__ __forceinline__ float MaterialAlpha(unsigned int materialIndex, float2 uv)
{
    if (materialIndex >= unsigned(gParams.materialCount)) return 1.0f;
    const DeviceMaterial m = gParams.materials[materialIndex];
    if (m.diffuseTexture == 0u) return 1.0f;
    return SampleTexture(m.diffuseTexture, uv).w;
}

__device__ __forceinline__ float SpecularLobe(const float3& wi, const float3& R, float nExp)
{
    return (nExp + 1.0f) * INV_TWO_PI * powf(fmaxf(dot3(wi, R), 0.0f), nExp);
}

// ---------------- 最近命中结果 ----------------
struct SurfaceHit {
    float   t;
    float3  normal;
    float2  uv;
    unsigned int materialIndex;
    bool    hit;
};

__device__ __forceinline__ SurfaceHit TraceClosest(const float3& ro, const float3& rd,
                                                   float tMax)
{
    unsigned int p0 = __float_as_uint(tMax);
    unsigned int p1 = 0u, p2 = 0u, p3 = 0u;
    unsigned int p4 = 0u, p5 = 0u, p6 = 0u, p7 = 0u;

    optixTrace(gParams.rootHandle,
               make_float3(ro.x, ro.y, ro.z), make_float3(rd.x, rd.y, rd.z),
               T_MIN, tMax, 0.0f,
               0xFFu, OPTIX_RAY_FLAG_DISABLE_ANYHIT,
               0u, 0u, 0u,
               p0, p1, p2, p3, p4, p5, p6, p7);

    SurfaceHit sh;
    sh.t = __uint_as_float(p0);
    sh.normal = make_float3(__uint_as_float(p1), __uint_as_float(p2), __uint_as_float(p3));
    sh.uv = make_float2(__uint_as_float(p4), __uint_as_float(p5));
    sh.materialIndex = p6;
    sh.hit = (sh.t < tMax);
    return sh;
}

// ---------------- 遮挡查询（阴影射线） ----------------
// 使用独立的 SBT record（miss/hit 索引 1），其 closesthit 不写完整 payload，
// anyhit 命中即置 p0=1。
__device__ __forceinline__ bool IsOccluded(const float3& ro, const float3& rd, float tMax)
{
    unsigned int p0 = 0u;
    unsigned int p1 = 0u, p2 = 0u, p3 = 0u;
    unsigned int p4 = 0u, p5 = 0u, p6 = 0u, p7 = 0u;

    optixTrace(gParams.rootHandle,
               make_float3(ro.x, ro.y, ro.z), make_float3(rd.x, rd.y, rd.z),
               T_MIN, tMax, 0.0f,
               0xFFu, OPTIX_RAY_FLAG_TERMINATE_ON_FIRST_HIT,
               1u, 0u, 1u,          // hit/miss SBT 都用 offset 1（阴影版本）
               p0, p1, p2, p3, p4, p5, p6, p7);
    return p0 != 0u;
}

// ---------------- AO 遮挡查询（背面剔除，避免复杂模型自遮蔽） ----------------
// 与阴影射线不同：AO 从表面沿半球射出，同一物体的背面三角形不应算遮蔽。
// 用 CULL_BACK_FACING_TRIANGLES 剔除背面，避免角色的薄片/发丝把自身压成黑轮廓。
__device__ __forceinline__ bool IsOccludedAO(const float3& ro, const float3& rd, float tMax)
{
    unsigned int p0 = 0u, p1 = 0u, p2 = 0u, p3 = 0u;
    unsigned int p4 = 0u, p5 = 0u, p6 = 0u, p7 = 0u;
    optixTrace(gParams.rootHandle,
               make_float3(ro.x, ro.y, ro.z), make_float3(rd.x, rd.y, rd.z),
               T_MIN, tMax, 0.0f,
               0xFFu,
               OPTIX_RAY_FLAG_TERMINATE_ON_FIRST_HIT | OPTIX_RAY_FLAG_CULL_BACK_FACING_TRIANGLES,
               1u, 0u, 1u,
               p0, p1, p2, p3, p4, p5, p6, p7);
    return p0 != 0u;
}

// ---------------- 直接光采样（NEE，与 GLSL 逐行对应） ----------------
__device__ __forceinline__ float3 SampleDirectLight(
    const float3& hitPos, const float3& N, const float3& R, float nExp,
    const float3& albedo, const float3& specular, unsigned int& rng)
{
    if (gParams.enableDirectLighting == 0 || gParams.lightCount <= 0)
        return make_float3(0.0f, 0.0f, 0.0f);

    // NEE 每次都采样一盏灯，与 GLSL 后端逐行一致。
    // 说明：曾尝试用 neeProbability 概率化采样并把 1/p 乘进 pdf，方向写反导致
    // 直接光贡献被错误缩小（光源预制体几乎不发光）；移除后再度与 GLSL 对齐。
    const int idx = min(int(Rand(rng) * float(gParams.lightCount)), gParams.lightCount - 1);
    const DeviceLight L = gParams.lights[idx];
    const int type = int(L.positionType[3]);

    float3 wi = make_float3(0.0f, 0.0f, 0.0f);
    float3 Le = make_float3(0.0f, 0.0f, 0.0f);
    float lightDist = gParams.tMax;
    float lightPdf = 1.0f;
    bool valid = false;

    if (type == 0) {
        const float3 d = make_float3(L.direction[0], L.direction[1], L.direction[2]);
        const float dl = length3(d);
        if (dl > 1e-8f) {
            wi = d * (-1.0f / dl);
            Le = make_float3(L.colorIntensity[0], L.colorIntensity[1], L.colorIntensity[2]);
            valid = true;
        }
    } else if (type == 1 || type == 2) {
        const float3 lp = make_float3(L.positionType[0], L.positionType[1], L.positionType[2]);
        const float3 toLight = lp - hitPos;
        const float d2 = dot3(toLight, toLight);
        if (d2 > 1e-8f) {
            const float d = sqrtf(d2);
            wi = toLight / d;
            const float atten = 1.0f / fmaxf(L.attenuation[0] + L.attenuation[1] * d
                                             + L.attenuation[2] * d2, 1e-4f);
            float spotFactor = 1.0f;
            if (type == 2) {
                const float3 sd = make_float3(L.direction[0], L.direction[1], L.direction[2]);
                const float sdl = length3(sd);
                if (sdl > 1e-8f) {
                    const float theta = dot3(wi, sd * (-1.0f / sdl));
                    const float eps = fmaxf(L.spot[0] - L.spot[1], 1e-4f);
                    spotFactor = fminf(fmaxf((theta - L.spot[1]) / eps, 0.0f), 1.0f);
                } else {
                    spotFactor = 0.0f;
                }
            }
            if (spotFactor > 0.0f) {
                Le = make_float3(L.colorIntensity[0], L.colorIntensity[1],
                                 L.colorIntensity[2]) * (atten * spotFactor);
                lightDist = d;
                valid = true;
            }
        }
    } else if (type == 3) {
        const float3 right = make_float3(L.areaRight[0], L.areaRight[1], L.areaRight[2]);
        const float3 up = make_float3(L.areaUp[0], L.areaUp[1], L.areaUp[2]);
        const float hw = L.areaRight[3];
        const float hh = L.areaUp[3];
        const float area = 4.0f * hw * hh;
        if (area > 1e-8f) {
            const float2 ruv = make_float2(Rand(rng), Rand(rng)) * 2.0f - 1.0f;
            const float3 lp = make_float3(L.positionType[0], L.positionType[1],
                                          L.positionType[2]);
            const float3 p = lp + right * (ruv.x * hw) + up * (ruv.y * hh);
            const float3 toLight = p - hitPos;
            const float d2 = dot3(toLight, toLight);
            if (d2 > 1e-8f) {
                const float d = sqrtf(d2);
                wi = toLight / d;
                const float3 nL = cross3(right, up);
                const float nl = length3(nL);
                const float cosL = nl > 1e-8f ? fabsf(dot3(nL / nl, wi)) : 1.0f;
                if (cosL > 1e-4f) {
                    Le = make_float3(L.colorIntensity[0], L.colorIntensity[1],
                                     L.colorIntensity[2]);
                    lightDist = d;
                    lightPdf = d2 / (area * cosL);
                    valid = true;
                }
            }
        }
    }

    if (!valid) return make_float3(0.0f, 0.0f, 0.0f);
    const float ndl = dot3(N, wi);
    if (ndl <= 0.0f) return make_float3(0.0f, 0.0f, 0.0f);

    const float3 shadowOrigin = hitPos + N * (SURFACE_BIAS * 2.0f);
    const float shadowMax = lightDist - fmaxf(SURFACE_BIAS * 4.0f, lightDist * 1e-4f);
    if (shadowMax <= 1e-4f || IsOccluded(shadowOrigin, wi, shadowMax))
        return make_float3(0.0f, 0.0f, 0.0f);

    const float3 f = albedo * INV_PI + specular * SpecularLobe(wi, R, nExp);
    const float selectionPdf = 1.0f / float(gParams.lightCount);
    const float totalPdf = fmaxf(lightPdf * selectionPdf, 1e-8f);
    return (f * Le) * (ndl / totalPdf);
}

__device__ __forceinline__ float3 EnvironmentRadiance(const float3& rd)
{
    const float h = fminf(fmaxf(rd.y * 0.5f + 0.5f, 0.0f), 1.0f);
    return gParams.envGround * (1.0f - h) + gParams.envSky * h;
}

// ---------------- 路径积分 ----------------
__device__ float3 IntegratePath(float3 ro, float3 rd, unsigned int& rng)
{
    float3 radiance = make_float3(0.0f, 0.0f, 0.0f);
    float3 throughput = make_float3(1.0f, 1.0f, 1.0f);
    const int depthLimit = min(max(gParams.maxDepth, 1), 64);
    const float3 LUM = make_float3(0.2126f, 0.7152f, 0.0722f);

    for (int depth = 0; depth < 64; ++depth) {
        const SurfaceHit sh = TraceClosest(ro, rd, gParams.tMax);
        if (!sh.hit) {
            radiance += throughput * EnvironmentRadiance(rd);
            break;
        }

        const float3 hitPos = ro + rd * sh.t;
        unsigned int matIdx = sh.materialIndex;
        if (gParams.materialCount <= 0) break;
        if (matIdx >= unsigned(gParams.materialCount)) matIdx = 0u;
        const DeviceMaterial mat = gParams.materials[matIdx];

        const float3 emission = maxf3(make_float3(mat.emission[0], mat.emission[1],
                                                  mat.emission[2]), 0.0f);
        const float3 albedo = MaterialAlbedo(mat, sh.uv);
        const float3 specular = maxf3(make_float3(mat.specular[0], mat.specular[1],
                                                  mat.specular[2]), 0.0f);

        radiance += throughput * emission;

        // 双面几何：法线翻向射线来向一侧
        float3 N = sh.normal;
        if (dot3(N, rd) > 0.0f) N = N * -1.0f;
        const float3 R = reflect3(rd * -1.0f, N);
        const float nExp = fmaxf(mat.shininess, 1.0f);

        radiance += throughput * SampleDirectLight(hitPos, N, R, nExp, albedo, specular, rng);

        if (depth + 1 >= depthLimit) break;

        const float lumD = dot3(albedo, LUM);
        const float lumS = dot3(specular, LUM);
        if (lumD + lumS <= 1e-8f) break;

        const float pD = lumD / (lumD + lumS);
        const float pS = 1.0f - pD;

        float3 wi;
        if (Rand(rng) >= pS) {
            const float u1 = Rand(rng);
            const float u2 = Rand(rng);
            const float r = sqrtf(u1);
            const float phi = TWO_PI * u2;
            float3 T, B;
            BuildONB(N, T, B);
            wi = normalize3(T * (r * cosf(phi)) + B * (r * sinf(phi))
                            + N * sqrtf(fmaxf(0.0f, 1.0f - u1)));
        } else {
            const float u1 = Rand(rng);
            const float u2 = Rand(rng);
            const float cosA = powf(u1, 1.0f / (nExp + 1.0f));
            const float sinA = sqrtf(fmaxf(0.0f, 1.0f - cosA * cosA));
            const float phi = TWO_PI * u2;
            float3 T, B;
            BuildONB(R, T, B);
            wi = normalize3(T * (sinA * cosf(phi)) + B * (sinA * sinf(phi)) + R * cosA);
        }

        const float cosTheta = dot3(N, wi);
        if (cosTheta <= 1e-6f) break;

        const float lobeS = SpecularLobe(wi, R, nExp);
        const float pdfD = cosTheta * INV_PI;
        const float pdf = fmaxf(pD * pdfD + pS * lobeS, 1e-8f);
        const float3 weight = (albedo * INV_PI + specular * lobeS) * (cosTheta / pdf);
        throughput *= weight;

        if (gParams.enableRR != 0 && depth >= gParams.rrStartDepth) {
            const float pSurvive = fminf(fmaxf(
                fmaxf(throughput.x, fmaxf(throughput.y, throughput.z)), 0.05f), 0.95f);
            if (Rand(rng) >= pSurvive) break;
            throughput /= pSurvive;
        }

        if (fmaxf(throughput.x, fmaxf(throughput.y, throughput.z)) < 1e-5f) break;

        ro = hitPos + N * SURFACE_BIAS;
        rd = wi;
    }

    return radiance;
}

// ---------------- Raygen ----------------
extern "C" __global__ void __raygen__pathtrace()
{
    const uint3 idx = optixGetLaunchIndex();
    if (idx.x >= unsigned(gParams.width) || idx.y >= unsigned(gParams.height)) return;

    const unsigned int px = idx.x;
    const unsigned int py = idx.y;
    const int pixelIndex = int(py) * gParams.width + int(px);

    float3 sampleSum = make_float3(0.0f, 0.0f, 0.0f);
    const int spp = min(max(gParams.samplesPerFrame, 1), 32);

    for (int s = 0; s < spp; ++s) {
        const unsigned int sampleIdx = unsigned(gParams.sampleIndex + s);
        unsigned int rng = MakeSeed(px, py, sampleIdx);

        const float2 jitter = make_float2(Rand(rng), Rand(rng));
        const float2 ndc = make_float2(
            ((float(px) + jitter.x) / float(gParams.width)) * 2.0f - 1.0f,
            ((float(py) + jitter.y) / float(gParams.height)) * 2.0f - 1.0f
        );
        const float3 rd = normalize3(
            gParams.camFront
            + gParams.camRight * (ndc.x * gParams.aspect * gParams.tanHalfFovY)
            + gParams.camUp * (ndc.y * gParams.tanHalfFovY)
        );

        // 引导图：首帧用一条主射线取法线/深度/albedo
        if (s == 0 && gParams.writeGuide != 0) {
            const SurfaceHit gh = TraceClosest(gParams.camPos, rd, gParams.tMax);
            if (gh.hit) {
                float3 gN = gh.normal;
                if (dot3(gN, rd) > 0.0f) gN = gN * -1.0f;
                unsigned int gmi = gh.materialIndex;
                if (gmi >= unsigned(gParams.materialCount)) gmi = 0u;
                const float3 alb = gParams.materialCount > 0
                    ? MaterialAlbedo(gParams.materials[gmi], gh.uv)
                    : make_float3(0.0f, 0.0f, 0.0f);
                gParams.guideNormalDepth[pixelIndex] = make_float4(gN.x, gN.y, gN.z, gh.t);
                gParams.guideAlbedo[pixelIndex] = make_float4(alb.x, alb.y, alb.z, 1.0f);
            } else {
                gParams.guideNormalDepth[pixelIndex] = make_float4(0.0f, 0.0f, 0.0f, -1.0f);
                gParams.guideAlbedo[pixelIndex] = make_float4(0.0f, 0.0f, 0.0f, 0.0f);
            }
        }

        float3 color = IntegratePath(gParams.camPos, rd, rng);
        if (isnan(color.x) || isnan(color.y) || isnan(color.z) ||
            isinf(color.x) || isinf(color.y) || isinf(color.z)) {
            color = make_float3(0.0f, 0.0f, 0.0f);
        }
        color.x = fminf(fmaxf(color.x, 0.0f), FIREFLY_CLAMP);
        color.y = fminf(fmaxf(color.y, 0.0f), FIREFLY_CLAMP);
        color.z = fminf(fmaxf(color.z, 0.0f), FIREFLY_CLAMP);
        sampleSum += color;
    }

    const float4 prev = gParams.accum[pixelIndex];
    float4 accumOut;
    if (gParams.sampleIndex == 0) {
        accumOut = make_float4(sampleSum.x, sampleSum.y, sampleSum.z, float(spp));
    } else {
        accumOut = make_float4(prev.x + sampleSum.x,
                               prev.y + sampleSum.y,
                               prev.z + sampleSum.z,
                               prev.w + float(spp));
    }
    gParams.accum[pixelIndex] = accumOut;

    // 归一化 HDR 直接输出（供 OptiX AI Denoiser 使用，省掉单独的 normalize kernel）
    if (gParams.hdrOut) {
        const float inv = 1.0f / fmaxf(accumOut.w, 1.0f);
        gParams.hdrOut[pixelIndex] = make_float4(accumOut.x * inv, accumOut.y * inv,
                                                 accumOut.z * inv, 1.0f);
    }
}

// ---------------- Closest hit（主射线版本，SBT offset 0） ----------------
extern "C" __global__ void __closesthit__pathtrace()
{
    unsigned int prim = optixGetPrimitiveIndex();
    if (prim >= unsigned(gParams.triCount)) prim = 0u; // 边界保护
    const float2 bary = optixGetTriangleBarycentrics();
    const float u = bary.x;
    const float v = bary.y;
    const float w = 1.0f - u - v;

    // 从 triangle buffer 读 v0/e1/e2 还原三个顶点
    const float4 t0 = gParams.triangles[prim * 3u + 0u];
    const float4 t1 = gParams.triangles[prim * 3u + 1u];
    const float4 t2 = gParams.triangles[prim * 3u + 2u];
    const float3 v0 = make_float3(t0.x, t0.y, t0.z);
    const float3 v1 = v0 + make_float3(t1.x, t1.y, t1.z);
    const float3 v2 = v0 + make_float3(t2.x, t2.y, t2.z);

    const float3 geoNormal = normalize3(cross3(v1 - v0, v2 - v0));

    // 着色法线：插值三个角点的平滑顶点法线，消除"一格一格"的平面着色网格感。
    // 若未上传法线缓冲（gParams.normals 为空）或插值结果退化，回退到几何面法线。
    float3 shadingNormal = geoNormal;
    if (gParams.normals) {
        const float4 n0 = gParams.normals[prim * 3u + 0u];
        const float4 n1 = gParams.normals[prim * 3u + 1u];
        const float4 n2 = gParams.normals[prim * 3u + 2u];
        const float3 interpolated = make_float3(
            n0.x * w + n1.x * u + n2.x * v,
            n0.y * w + n1.y * u + n2.y * v,
            n0.z * w + n1.z * u + n2.z * v);
        if (dot3(interpolated, interpolated) > 1e-12f)
            shadingNormal = normalize3(interpolated);
    }

    // UV 插值
    const float2 uv0 = gParams.uvs[prim * 3u + 0u];
    const float2 uv1 = gParams.uvs[prim * 3u + 1u];
    const float2 uv2 = gParams.uvs[prim * 3u + 2u];
    const float2 uv = make_float2(uv0.x * w + uv1.x * u + uv2.x * v,
                                  uv0.y * w + uv1.y * u + uv2.y * v);

    const unsigned int mi = gParams.triMaterial[prim];

    optixSetPayload_0(__float_as_uint(optixGetRayTmax()));
    optixSetPayload_1(__float_as_uint(shadingNormal.x));
    optixSetPayload_2(__float_as_uint(shadingNormal.y));
    optixSetPayload_3(__float_as_uint(shadingNormal.z));
    optixSetPayload_4(__float_as_uint(uv.x));
    optixSetPayload_5(__float_as_uint(uv.y));
    optixSetPayload_6(mi);
}

// ---------------- Any hit（主射线版本：alpha 裁剪） ----------------
extern "C" __global__ void __anyhit__pathtrace()
{
    unsigned int prim = optixGetPrimitiveIndex();
    if (prim >= unsigned(gParams.triCount)) prim = 0u; // 边界保护
    const unsigned int mi = gParams.triMaterial[prim];
    if (mi < unsigned(gParams.materialCount)) {
        const DeviceMaterial m = gParams.materials[mi];
        if (m.diffuseTexture != 0u) {
            const float2 bary = optixGetTriangleBarycentrics();
            const float2 uv0 = gParams.uvs[prim * 3u + 0u];
            const float2 uv1 = gParams.uvs[prim * 3u + 1u];
            const float2 uv2 = gParams.uvs[prim * 3u + 2u];
            const float w = 1.0f - bary.x - bary.y;
            const float2 uv = make_float2(uv0.x * w + uv1.x * bary.x + uv2.x * bary.y,
                                          uv0.y * w + uv1.y * bary.x + uv2.y * bary.y);
            const float4 tex = SampleTexture(m.diffuseTexture, uv);
            if (tex.w < ALPHA_CUTOFF) {
                optixIgnoreIntersection();
                return;
            }
        }
    }
}

// ---------------- Miss（主射线版本） ----------------
extern "C" __global__ void __miss__pathtrace()
{
    // p0 保持 tMax（raygen 初始化），表示未命中。
}

// ---------------- Shadow: closest hit（SBT offset 1） ----------------
extern "C" __global__ void __closesthit__shadow()
{
    // 阴影射线用 TERMINATE_ON_FIRST_HIT，命中即遮挡；anyhit 负责 alpha 裁剪。
    optixSetPayload_0(1u);
}

// ---------------- Shadow: any hit（alpha 裁剪） ----------------
extern "C" __global__ void __anyhit__shadow()
{
    unsigned int prim = optixGetPrimitiveIndex();
    if (prim >= unsigned(gParams.triCount)) prim = 0u; // 边界保护
    const unsigned int mi = gParams.triMaterial[prim];
    if (mi < unsigned(gParams.materialCount)) {
        const DeviceMaterial m = gParams.materials[mi];
        if (m.diffuseTexture != 0u) {
            const float2 bary = optixGetTriangleBarycentrics();
            const float2 uv0 = gParams.uvs[prim * 3u + 0u];
            const float2 uv1 = gParams.uvs[prim * 3u + 1u];
            const float2 uv2 = gParams.uvs[prim * 3u + 2u];
            const float w = 1.0f - bary.x - bary.y;
            const float2 uv = make_float2(uv0.x * w + uv1.x * bary.x + uv2.x * bary.y,
                                          uv0.y * w + uv1.y * bary.x + uv2.y * bary.y);
            const float4 tex = SampleTexture(m.diffuseTexture, uv);
            if (tex.w < ALPHA_CUTOFF) {
                optixIgnoreIntersection();
                return;
            }
        }
    }
    optixSetPayload_0(1u);
    optixTerminateRay();
}

// ---------------- Shadow: miss ----------------
extern "C" __global__ void __miss__shadow()
{
    optixSetPayload_0(0u);
}

// ===========================================================================
// 单次光线追踪 + 混合渲染 raygen
// 每像素：1 条主射线求交 → 主方向光阴影射线 → N 条余弦半球 AO 射线。
// 输出 float4 = (阴影可见度, AO 遮蔽度, 命中标记, 未用)。
// 复用 pathtrace 的 hit/miss 程序组（SBT offset 0）与 shadow 程序组（offset 1）。
// ===========================================================================
extern "C" __global__ void __raygen__hybrid()
{
    const uint3 idx = optixGetLaunchIndex();
    const uint3 dim = optixGetLaunchDimensions();
    const unsigned int px = idx.x, py = idx.y;
    const int pixelIndex = int(py) * int(dim.x) + int(px);
    if (px >= unsigned(gParams.width) || py >= unsigned(gParams.height)) return;

    // 输出默认：背景（未命中）遮蔽因子为 1，不影响光栅化画面
    float visibility = 1.0f;
    float ao = 1.0f;
    float hitFlag = 0.0f;

    const float2 ndc = make_float2(
        ((float(px) + 0.5f) / float(dim.x)) * 2.0f - 1.0f,
        ((float(py) + 0.5f) / float(dim.y)) * 2.0f - 1.0f
    );
    const float3 rd = normalize3(
        gParams.camFront
        + gParams.camRight * (ndc.x * gParams.aspect * gParams.tanHalfFovY)
        + gParams.camUp    * (ndc.y * gParams.tanHalfFovY)
    );

    const SurfaceHit sh = TraceClosest(gParams.camPos, rd, gParams.tMax);
    if (sh.hit) {
        hitFlag = 1.0f;
        const float3 hitPos = gParams.camPos + rd * sh.t;
        const float3 N = normalize3(sh.normal);

        // hybrid 专用表面偏移：SURFACE_BIAS(1e-3) 对精细模型（薄片/透明发丝）太小，
        // 射线起点仍陷在表面内 → 自遮蔽 → 模型被 AO/阴影压成黑轮廓。
        // 按命中距离自适应：远处用更大偏移，近处保持精度；上限 0.05。
        const float hybridBias = fminf(fmaxf(sh.t * 0.002f, 0.01f), 0.05f);

        // ---------- 主方向光硬阴影 ----------
        // 取第一个有方向的直射光（type==0 方向光，或点/聚光按其方向近似）。
        // 与光栅化 Blinn-Phong 的"无阴影直接光"叠加：可见度 1 保持，遮挡则压暗。
        if (gParams.lightCount > 0) {
            const DeviceLight L0 = gParams.lights[0];
            float3 toLight;
            float shadowMax = gParams.tMax;
            const int ltype = int(L0.positionType[3]);
            if (ltype == 0) {
                // 方向光：direction 是照射行进方向，取反为指向光源
                toLight = normalize3(make_float3(-L0.direction[0], -L0.direction[1], -L0.direction[2]));
            } else {
                // 点/聚光：从命中点指向光源位置
                toLight = make_float3(L0.positionType[0] - hitPos.x,
                                      L0.positionType[1] - hitPos.y,
                                      L0.positionType[2] - hitPos.z);
                shadowMax = length3(toLight) - hybridBias;
                toLight = normalize3(toLight);
            }
            if (dot3(N, toLight) > 0.0f) {
                const float3 shadowOrigin = hitPos + N * hybridBias;
                visibility = IsOccluded(shadowOrigin, toLight, fmaxf(shadowMax, hybridBias)) ? 0.0f : 1.0f;
            }
        }

        // ---------- AO：余弦半球短射线统计遮蔽比例 ----------
        const int aoSamples = min(max(gParams.hybridAoSamples, 1), 16);
        if (aoSamples > 0 && gParams.hybridAoRadius > 0.0f) {
            unsigned int rng = MakeSeed(px, py, 0u);
            float3 T, B;
            BuildONB(N, T, B);
            float occluded = 0.0f;
            for (int s = 0; s < aoSamples; ++s) {
                const float r1 = Rand(rng), r2 = Rand(rng);
                const float phi = TWO_PI * r1;
                const float cosT = sqrtf(1.0f - r2);
                const float sinT = sqrtf(fmaxf(r2, 0.0f));
                const float3 dir = normalize3(T * (cosf(phi) * sinT) + B * (sinf(phi) * sinT) + N * cosT);
                const float3 aoOrigin = hitPos + N * hybridBias;
                if (IsOccludedAO(aoOrigin, dir, gParams.hybridAoRadius)) occluded += 1.0f;
            }
            ao = 1.0f - occluded / float(aoSamples);
        }
    }

    gParams.hybridOut[pixelIndex] = make_float4(visibility, ao, hitFlag, 1.0f);
}
