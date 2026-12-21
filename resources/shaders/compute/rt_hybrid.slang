// resources/shaders/compute/rt_hybrid.slang (Vulkan / Slang)
// 混合渲染遮蔽因子（Vulkan 计算着色器）：
//   对每像素主射线求交（TLAS/BLAS 两级遍历），命中后计算：
//     r = 阴影可见度（逐灯投射阴影射线，按贡献加权平均）
//     g = 环境光遮蔽（半球余弦加权采样，半径 uAoRadius）
//     b = 命中标记（1=命中几何，0=背景）
// 输出 rgba32f 图像，由 hybrid_composite 片元着色器与光栅化颜色相乘。
// 绑定：0 TLAS节点 1 实例 2 BLAS节点 3 三角形 4 材质(占位) 5 灯光 6 输出图像 7 UBO

struct GpuLight {
    float4 positionType;
    float4 direction;
    float4 colorIntensity;
    float4 attenuation;
    float4 spot;
    float4 areaRight;
    float4 areaUp;
};

struct HybridUBO {
    float3 uCamPos;
    float3 uCamRight;
    float3 uCamUp;
    float3 uCamFront;
    float uTanHalfFovY;
    float uAspect;
    float uTMax;
    float2 uResolution;
    int uAoSamples;
    float uAoRadius;
    int uLightCount;
    uint uFrame;
};

[[vk::binding(0, 0)]] StructuredBuffer<float4> gTLASNodes;
[[vk::binding(1, 0)]] StructuredBuffer<uint4> gInstances;
[[vk::binding(2, 0)]] StructuredBuffer<float4> gBLASNodes;
[[vk::binding(3, 0)]] StructuredBuffer<float4> gTris;
[[vk::binding(4, 0)]] StructuredBuffer<float4> gMaterialDummy;
[[vk::binding(5, 0)]] StructuredBuffer<GpuLight> gLights;
[[vk::binding(6, 0), vk::image_format("rgba32f")]] RWTexture2D<float4> gOutput;
[[vk::binding(7, 0)]] ConstantBuffer<HybridUBO> U;

#define uCamPos       U.uCamPos
#define uCamRight     U.uCamRight
#define uCamUp        U.uCamUp
#define uCamFront     U.uCamFront
#define uTanHalfFovY  U.uTanHalfFovY
#define uAspect       U.uAspect
#define uTMax         U.uTMax
#define uResolution   U.uResolution
#define uAoSamples    U.uAoSamples
#define uAoRadius     U.uAoRadius
#define uLightCount   U.uLightCount
#define uFrame        U.uFrame

static const uint  LEAF_FLAG = 0x80000000u;
static const uint  TRI_MASK  = 0x00FFFFFFu;
static const int   STACK_CAP = 64;
static const int   TLAS_STACK_CAP = 48;
static const float T_MIN     = 1e-4;
static const float FAR_DIST  = 1e30;
static const float PI        = 3.14159265358979323846;

float3 SafeInvDir(float3 d) {
    float3 s = float3(
        d.x >= 0.0 ? max(d.x, 1e-8) : min(d.x, -1e-8),
        d.y >= 0.0 ? max(d.y, 1e-8) : min(d.y, -1e-8),
        d.z >= 0.0 ? max(d.z, 1e-8) : min(d.z, -1e-8)
    );
    return 1.0 / s;
}

bool TraceClosest(float3 ro, float3 rd, float tMaxIn, out float3 outN, out float outT, out uint outMat) {
    outN = float3(0.0, 0.0, 0.0);
    outT = tMaxIn;
    outMat = 0u;
    bool hit = false;
    float bestT = tMaxIn;
    const float3 invDir = SafeInvDir(rd);

    uint tstack[TLAS_STACK_CAP];
    int tsp = 0;
    uint tref = 0u;
    while (true) {
        if ((tref & LEAF_FLAG) != 0u) {
            const uint instIdx = tref & 0x7FFFFFFFu;
            const uint4 inst = gInstances[instIdx];
            const uint nodeOff = inst.x;
            const uint triOff = inst.y;

            uint bstack[STACK_CAP];
            int bsp = 0;
            uint bref = 0u;
            while (true) {
                if ((bref & LEAF_FLAG) != 0u) {
                    const uint primCount = (bref >> 24) & 127u;
                    const uint firstTri = bref & TRI_MASK;
                    for (uint i = 0u; i < primCount; ++i) {
                        const uint base = (triOff + firstTri + i) * 3u;
                        const float3 v0 = gTris[base].xyz;
                        const float3 e1 = gTris[base + 1u].xyz;
                        const float3 e2 = gTris[base + 2u].xyz;
                        const float3 pvec = cross(rd, e2);
                        const float det = dot(e1, pvec);
                        if (abs(det) < 1e-8) continue;
                        const float invDet = 1.0 / det;
                        const float3 tvec = ro - v0;
                        const float u = dot(tvec, pvec) * invDet;
                        if (u < 0.0 || u > 1.0) continue;
                        const float3 qvec = cross(tvec, e1);
                        const float v = dot(rd, qvec) * invDet;
                        if (v < 0.0 || u + v > 1.0) continue;
                        const float t = dot(e2, qvec) * invDet;
                        if (t > T_MIN && t < bestT) {
                            bestT = t;
                            outN = normalize(cross(e1, e2));
                            outMat = asuint(gTris[base + 1u].w);
                            hit = true;
                        }
                    }
                    if (bsp == 0) break;
                    bref = bstack[--bsp];
                    continue;
                }
                const uint nb = (nodeOff + bref) * 4u;
                const float4 nl0 = gBLASNodes[nb + 0u];
                const float4 nl1 = gBLASNodes[nb + 1u];
                const float4 nr0 = gBLASNodes[nb + 2u];
                const float4 nr1 = gBLASNodes[nb + 3u];
                const uint leftRef = asuint(nl0.w);
                const uint rightRef = asuint(nl1.w);

                const float3 t1a = (nl0.xyz - ro) * invDir;
                const float3 t2a = (nl1.xyz - ro) * invDir;
                const float tminA = max(max(min(t1a.x, t2a.x), min(t1a.y, t2a.y)), min(t1a.z, t2a.z));
                const float tmaxA = min(min(max(t1a.x, t2a.x), max(t1a.y, t2a.y)), max(t1a.z, t2a.z));
                const float3 t1b = (nr0.xyz - ro) * invDir;
                const float3 t2b = (nr1.xyz - ro) * invDir;
                const float tminB = max(max(min(t1b.x, t2b.x), min(t1b.y, t2b.y)), min(t1b.z, t2b.z));
                const float tmaxB = min(min(max(t1b.x, t2b.x), max(t1b.y, t2b.y)), max(t1b.z, t2b.z));

                float dist1 = FAR_DIST, dist2 = FAR_DIST;
                if (tmaxA >= tminA && tminA < bestT && tmaxA >= 0.0) dist1 = tminA;
                if (tmaxB >= tminB && tminB < bestT && tmaxB >= 0.0) dist2 = tminB;
                uint lidx = leftRef, ridx = rightRef;
                if (dist1 > dist2) {
                    const float td = dist1; dist1 = dist2; dist2 = td;
                    const uint ti = lidx; lidx = ridx; ridx = ti;
                }
                if (dist1 == FAR_DIST) {
                    if (bsp == 0) break;
                    bref = bstack[--bsp];
                } else {
                    bref = lidx;
                    if (dist2 != FAR_DIST && bsp < STACK_CAP) bstack[bsp++] = ridx;
                }
            }
            if (tsp == 0) break;
            tref = tstack[--tsp];
            continue;
        }

        const uint nb = tref * 4u;
        const float4 nl0 = gTLASNodes[nb + 0u];
        const float4 nl1 = gTLASNodes[nb + 1u];
        const float4 nr0 = gTLASNodes[nb + 2u];
        const float4 nr1 = gTLASNodes[nb + 3u];
        const uint leftRef = asuint(nl0.w);
        const uint rightRef = asuint(nl1.w);

        const float3 t1a = (nl0.xyz - ro) * invDir;
        const float3 t2a = (nl1.xyz - ro) * invDir;
        const float tminA = max(max(min(t1a.x, t2a.x), min(t1a.y, t2a.y)), min(t1a.z, t2a.z));
        const float tmaxA = min(min(max(t1a.x, t2a.x), max(t1a.y, t2a.y)), max(t1a.z, t2a.z));
        const float3 t1b = (nr0.xyz - ro) * invDir;
        const float3 t2b = (nr1.xyz - ro) * invDir;
        const float tminB = max(max(min(t1b.x, t2b.x), min(t1b.y, t2b.y)), min(t1b.z, t2b.z));
        const float tmaxB = min(min(max(t1b.x, t2b.x), max(t1b.y, t2b.y)), max(t1b.z, t2b.z));

        float dist1 = FAR_DIST, dist2 = FAR_DIST;
        if (tmaxA >= tminA && tminA < bestT && tmaxA >= 0.0) dist1 = tminA;
        if (tmaxB >= tminB && tminB < bestT && tmaxB >= 0.0) dist2 = tminB;
        uint lidx = leftRef, ridx = rightRef;
        if (dist1 > dist2) {
            const float td = dist1; dist1 = dist2; dist2 = td;
            const uint ti = lidx; lidx = ridx; ridx = ti;
        }
        if (dist1 == FAR_DIST) {
            if (tsp == 0) break;
            tref = tstack[--tsp];
        } else {
            tref = lidx;
            if (dist2 != FAR_DIST && tsp < TLAS_STACK_CAP) tstack[tsp++] = ridx;
        }
    }
    outT = bestT;
    return hit;
}

bool TraceAny(float3 ro, float3 rd, float tMaxIn) {
    const float3 invDir = SafeInvDir(rd);
    const float tmaxLimit = tMaxIn;

    uint tstack[TLAS_STACK_CAP];
    int tsp = 0;
    uint tref = 0u;
    while (true) {
        if ((tref & LEAF_FLAG) != 0u) {
            const uint instIdx = tref & 0x7FFFFFFFu;
            const uint4 inst = gInstances[instIdx];
            const uint nodeOff = inst.x;
            const uint triOff = inst.y;

            uint bstack[STACK_CAP];
            int bsp = 0;
            uint bref = 0u;
            while (true) {
                if ((bref & LEAF_FLAG) != 0u) {
                    const uint primCount = (bref >> 24) & 127u;
                    const uint firstTri = bref & TRI_MASK;
                    for (uint i = 0u; i < primCount; ++i) {
                        const uint base = (triOff + firstTri + i) * 3u;
                        const float3 v0 = gTris[base].xyz;
                        const float3 e1 = gTris[base + 1u].xyz;
                        const float3 e2 = gTris[base + 2u].xyz;
                        const float3 pvec = cross(rd, e2);
                        const float det = dot(e1, pvec);
                        if (abs(det) < 1e-8) continue;
                        const float invDet = 1.0 / det;
                        const float3 tvec = ro - v0;
                        const float u = dot(tvec, pvec) * invDet;
                        if (u < 0.0 || u > 1.0) continue;
                        const float3 qvec = cross(tvec, e1);
                        const float v = dot(rd, qvec) * invDet;
                        if (v < 0.0 || u + v > 1.0) continue;
                        const float t = dot(e2, qvec) * invDet;
                        if (t > T_MIN && t < tmaxLimit) return true;
                    }
                    if (bsp == 0) break;
                    bref = bstack[--bsp];
                    continue;
                }
                const uint nb = (nodeOff + bref) * 4u;
                const float4 nl0 = gBLASNodes[nb + 0u];
                const float4 nl1 = gBLASNodes[nb + 1u];
                const float4 nr0 = gBLASNodes[nb + 2u];
                const float4 nr1 = gBLASNodes[nb + 3u];
                const uint leftRef = asuint(nl0.w);
                const uint rightRef = asuint(nl1.w);

                const float3 t1a = (nl0.xyz - ro) * invDir;
                const float3 t2a = (nl1.xyz - ro) * invDir;
                const float tminA = max(max(min(t1a.x, t2a.x), min(t1a.y, t2a.y)), min(t1a.z, t2a.z));
                const float tmaxA = min(min(max(t1a.x, t2a.x), max(t1a.y, t2a.y)), max(t1a.z, t2a.z));
                const float3 t1b = (nr0.xyz - ro) * invDir;
                const float3 t2b = (nr1.xyz - ro) * invDir;
                const float tminB = max(max(min(t1b.x, t2b.x), min(t1b.y, t2b.y)), min(t1b.z, t2b.z));
                const float tmaxB = min(min(max(t1b.x, t2b.x), max(t1b.y, t2b.y)), max(t1b.z, t2b.z));

                const bool hitA = (tmaxA >= tminA) && (tminA < tmaxLimit) && (tmaxA >= 0.0);
                const bool hitB = (tmaxB >= tminB) && (tminB < tmaxLimit) && (tmaxB >= 0.0);
                if (!hitA && !hitB) {
                    if (bsp == 0) break;
                    bref = bstack[--bsp];
                    continue;
                }
                if (hitA && hitB) {
                    if (tminA <= tminB) {
                        if (bsp < STACK_CAP) bstack[bsp++] = rightRef;
                        bref = leftRef;
                    } else {
                        if (bsp < STACK_CAP) bstack[bsp++] = leftRef;
                        bref = rightRef;
                    }
                } else {
                    bref = hitA ? leftRef : rightRef;
                }
            }
            if (tsp == 0) break;
            tref = tstack[--tsp];
            continue;
        }

        const uint nb = tref * 4u;
        const float4 nl0 = gTLASNodes[nb + 0u];
        const float4 nl1 = gTLASNodes[nb + 1u];
        const float4 nr0 = gTLASNodes[nb + 2u];
        const float4 nr1 = gTLASNodes[nb + 3u];
        const uint leftRef = asuint(nl0.w);
        const uint rightRef = asuint(nl1.w);

        const float3 t1a = (nl0.xyz - ro) * invDir;
        const float3 t2a = (nl1.xyz - ro) * invDir;
        const float tminA = max(max(min(t1a.x, t2a.x), min(t1a.y, t2a.y)), min(t1a.z, t2a.z));
        const float tmaxA = min(min(max(t1a.x, t2a.x), max(t1a.y, t2a.y)), max(t1a.z, t2a.z));
        const float3 t1b = (nr0.xyz - ro) * invDir;
        const float3 t2b = (nr1.xyz - ro) * invDir;
        const float tminB = max(max(min(t1b.x, t2b.x), min(t1b.y, t2b.y)), min(t1b.z, t2b.z));
        const float tmaxB = min(min(max(t1b.x, t2b.x), max(t1b.y, t2b.y)), max(t1b.z, t2b.z));

        const bool hitA = (tmaxA >= tminA) && (tminA < tmaxLimit) && (tmaxA >= 0.0);
        const bool hitB = (tmaxB >= tminB) && (tminB < tmaxLimit) && (tmaxB >= 0.0);
        if (!hitA && !hitB) {
            if (tsp == 0) break;
            tref = tstack[--tsp];
            continue;
        }
        if (hitA && hitB) {
            if (tminA <= tminB) {
                if (tsp < TLAS_STACK_CAP) tstack[tsp++] = rightRef;
                tref = leftRef;
            } else {
                if (tsp < TLAS_STACK_CAP) tstack[tsp++] = leftRef;
                tref = rightRef;
            }
        } else {
            tref = hitA ? leftRef : rightRef;
        }
    }
    return false;
}

uint RngNext(inout uint s) {
    s ^= (s << 13);
    s ^= (s >> 17);
    s ^= (s << 5);
    return s;
}

float RngFloat(inout uint s) {
    return float(RngNext(s) & 0x00FFFFFFu) / 16777216.0;
}

float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

float ShadowVisibility(float3 P, float3 N, inout uint rng) {
    const int lightCount = min(uLightCount, 64);
    if (lightCount <= 0) return 1.0;
    const float3 origin = P + N * 1e-3;
    float sumW = 0.0, sumVis = 0.0;
    for (int i = 0; i < lightCount; ++i) {
        const GpuLight L = gLights[i];
        const int type = int(L.positionType.w + 0.5);
        float3 toL;
        float maxDist;
        float weight;
        const float lum = Luma(L.colorIntensity.rgb);
        if (type == 0) {
            toL = -normalize(L.direction.xyz + float3(0.0, 0.0, 1e-9));
            maxDist = FAR_DIST;
            weight = lum * max(dot(N, toL), 0.0);
        } else if (type == 1) {
            const float3 v = L.positionType.xyz - P;
            const float d = length(v);
            toL = v / max(d, 1e-6);
            const float att = 1.0 / max(L.attenuation.x + L.attenuation.y * d + L.attenuation.z * d * d, 1e-4);
            maxDist = d - 1e-3;
            weight = lum * att * max(dot(N, toL), 0.0);
        } else if (type == 2) {
            const float3 v = L.positionType.xyz - P;
            const float d = length(v);
            toL = v / max(d, 1e-6);
            const float att = 1.0 / max(L.attenuation.x + L.attenuation.y * d + L.attenuation.z * d * d, 1e-4);
            const float3 ldir = normalize(L.direction.xyz + float3(0.0, 0.0, 1e-9));
            const float cosAngle = dot(-toL, ldir);
            const float cosInner = L.spot.x, cosOuter = L.spot.y;
            const float cone = clamp((cosAngle - cosOuter) / max(cosInner - cosOuter, 1e-4), 0.0, 1.0);
            maxDist = d - 1e-3;
            weight = lum * att * cone * max(dot(N, toL), 0.0);
        } else {
            const float sx = RngFloat(rng) * 2.0 - 1.0;
            const float sy = RngFloat(rng) * 2.0 - 1.0;
            const float3 sampleP = L.positionType.xyz
                + L.areaRight.xyz * (sx * L.areaRight.w)
                + L.areaUp.xyz * (sy * L.areaUp.w);
            const float3 v = sampleP - P;
            const float d = length(v);
            toL = v / max(d, 1e-6);
            maxDist = d - 1e-3;
            weight = lum * max(dot(N, toL), 0.0);
        }
        if (weight <= 1e-6 || maxDist <= 1e-3) continue;
        sumW += weight;
        if (!TraceAny(origin, toL, maxDist)) sumVis += weight;
    }
    return sumW > 1e-6 ? clamp(sumVis / sumW, 0.0, 1.0) : 1.0;
}

void BuildONB(float3 n, out float3 t, out float3 b) {
    const float3 up = abs(n.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

float AoVisibility(float3 P, float3 N, inout uint rng) {
    const int samples = clamp(uAoSamples, 1, 32);
    const float radius = max(uAoRadius, 1e-3);
    const float3 origin = P + N * 1e-3;
    float3 t, b;
    BuildONB(N, t, b);
    int occluded = 0;
    for (int s = 0; s < samples; ++s) {
        const float r1 = RngFloat(rng);
        const float r2 = RngFloat(rng);
        const float phi = 2.0 * PI * r1;
        const float cosTheta = sqrt(1.0 - r2);
        const float sinTheta = sqrt(r2);
        const float3 dir = normalize(t * (cos(phi) * sinTheta) + b * (sin(phi) * sinTheta) + N * cosTheta);
        if (TraceAny(origin, dir, radius)) ++occluded;
    }
    return 1.0 - float(occluded) / float(samples);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    const uint2 gid = tid.xy;
    if (gid.x >= uint(uResolution.x) || gid.y >= uint(uResolution.y)) return;
    const int2 pixel = int2(gid);

    const float2 ndc = (float2(gid) + 0.5) / uResolution * 2.0 - 1.0;
    const float3 rd = normalize(
        uCamFront
        + uCamRight * (ndc.x * uAspect * uTanHalfFovY)
        + uCamUp    * (ndc.y * uTanHalfFovY)
    );
    const float3 ro = uCamPos;

    float3 n; float t; uint mat;
    if (!TraceClosest(ro, rd, uTMax, n, t, mat)) {
        gOutput[pixel] = float4(1.0, 1.0, 0.0, 0.0);
        return;
    }
    const float3 P = ro + rd * t;
    float3 N = normalize(n);
    if (dot(N, rd) > 0.0) N = -N;

    uint rng = (uint(pixel.x) * 1973u) ^ (uint(pixel.y) * 9277u) ^ (uFrame * 26699u) ^ 0x9E3779B9u;
    if (rng == 0u) rng = 1u;
    rng = RngNext(rng);

    const float shadow = ShadowVisibility(P, N, rng);
    const float ao = AoVisibility(P, N, rng);
    gOutput[pixel] = float4(shadow, ao, 1.0, 1.0);
}
