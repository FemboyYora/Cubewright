// resources/shaders/compute/rt_primary.slang (Vulkan / Slang)
// 主射线求交（调试版）：每像素从相机发一条主射线，遍历 TLAS/BLAS 两级加速结构，
// 使用 Möller-Trumbore 求最近交点，写入两张 rgba32f 图像 + 统计计数 SSBO。
// 绑定：0 TLAS节点 1 实例 2 BLAS节点 3 三角形 4 统计SSBO 5 主结果图像 6 统计图像 7 UBO

struct PrimaryUBO {
    float3 uCamPos;
    float3 uCamRight;
    float3 uCamUp;
    float3 uCamFront;
    float uTanHalfFovY;
    float uAspect;
    float uTMax;
    float2 uResolution;
};

[[vk::binding(0, 0)]] StructuredBuffer<float4> gTLASNodes;
[[vk::binding(1, 0)]] StructuredBuffer<uint4> gInstances;
[[vk::binding(2, 0)]] StructuredBuffer<float4> gBLASNodes;
[[vk::binding(3, 0)]] StructuredBuffer<float4> gTris;
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> gStats;
[[vk::binding(5, 0), vk::image_format("rgba32f")]] RWTexture2D<float4> gImagePrimary;
[[vk::binding(6, 0), vk::image_format("rgba32f")]] RWTexture2D<float4> gImageStats;
[[vk::binding(7, 0)]] ConstantBuffer<PrimaryUBO> U;

#define uCamPos      U.uCamPos
#define uCamRight    U.uCamRight
#define uCamUp       U.uCamUp
#define uCamFront    U.uCamFront
#define uTanHalfFovY U.uTanHalfFovY
#define uAspect      U.uAspect
#define uTMax        U.uTMax
#define uResolution  U.uResolution

static const uint  LEAF_FLAG = 0x80000000u;
static const uint  TRI_MASK  = 0x00FFFFFFu;
static const int   STACK_CAP = 64;
static const int   TLAS_STACK_CAP = 48;
static const float T_MIN     = 1e-5;
static const float FAR_DIST  = 1e30;

groupshared uint sNodes;
groupshared uint sBoxes;
groupshared uint sTris;
groupshared uint sHits;

float3 SafeInvDir(float3 d) {
    float3 s = float3(
        d.x >= 0.0 ? max(d.x, 1e-8) : min(d.x, -1e-8),
        d.y >= 0.0 ? max(d.y, 1e-8) : min(d.y, -1e-8),
        d.z >= 0.0 ? max(d.z, 1e-8) : min(d.z, -1e-8)
    );
    return 1.0 / s;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    const uint2 gid = tid.xy;
    const int2 pixel = int2(gid);
    const bool inBounds = gid.x < uint(uResolution.x) && gid.y < uint(uResolution.y);

    uint nodesVisited = 0u;
    uint boxTests = 0u;
    uint triTests = 0u;
    bool hit = false;
    float bestT = uTMax;
    float3 bestN = float3(0.0, 0.0, 0.0);
    uint bestMaterial = 0u;

    if (inBounds) {
        float2 ndc = (float2(gid) + 0.5) / uResolution * 2.0 - 1.0;
        float3 rd = normalize(
            uCamFront
            + uCamRight * (ndc.x * uAspect * uTanHalfFovY)
            + uCamUp    * (ndc.y * uTanHalfFovY)
        );
        const float3 ro = uCamPos;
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
                            const uint slot = triOff + firstTri + i;
                            const uint base = slot * 3u;
                            const float3 v0 = gTris[base].xyz;
                            const float3 e1 = gTris[base + 1u].xyz;
                            const float3 e2 = gTris[base + 2u].xyz;

                            ++triTests;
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
                                bestN = normalize(cross(e1, e2));
                                bestMaterial = asuint(gTris[base + 1u].w);
                                hit = true;
                            }
                        }

                        if (bsp == 0) break;
                        bref = bstack[--bsp];
                        continue;
                    }

                    ++nodesVisited;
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

                    boxTests += 2u;

                    float dist1 = FAR_DIST, dist2 = FAR_DIST;
                    if (tmaxA >= tminA && tminA < bestT && tmaxA >= 0.0) dist1 = tminA;
                    if (tmaxB >= tminB && tminB < bestT && tmaxB >= 0.0) dist2 = tminB;

                    uint lidx = leftRef, ridx = rightRef;
                    if (dist1 > dist2) {
                        const float td = dist1; dist1 = dist2; dist2 = td;
                        const uint  ti = lidx;  lidx  = ridx;  ridx  = ti;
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

            ++nodesVisited;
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

            boxTests += 2u;

            float dist1 = FAR_DIST, dist2 = FAR_DIST;
            if (tmaxA >= tminA && tminA < bestT && tmaxA >= 0.0) dist1 = tminA;
            if (tmaxB >= tminB && tminB < bestT && tmaxB >= 0.0) dist2 = tminB;

            uint lidx = leftRef, ridx = rightRef;
            if (dist1 > dist2) {
                const float td = dist1; dist1 = dist2; dist2 = td;
                const uint  ti = lidx;  lidx  = ridx;  ridx  = ti;
            }

            if (dist1 == FAR_DIST) {
                if (tsp == 0) break;
                tref = tstack[--tsp];
            } else {
                tref = lidx;
                if (dist2 != FAR_DIST && tsp < TLAS_STACK_CAP) tstack[tsp++] = ridx;
            }
        }

        gImagePrimary[pixel] = hit ? float4(bestN, bestT) : float4(0.0, 0.0, 0.0, -1.0);
        gImageStats[pixel] = float4(
            float(nodesVisited),
            float(boxTests),
            float(triTests),
            hit ? float(bestMaterial) : -1.0
        );
    }

    const uint localIdx = (tid.x & 7u) + ((tid.y & 7u) << 3u);
    if (localIdx == 0u) {
        sNodes = 0u; sBoxes = 0u; sTris = 0u; sHits = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    if (inBounds) {
        InterlockedAdd(sNodes, nodesVisited);
        InterlockedAdd(sBoxes, boxTests);
        InterlockedAdd(sTris, triTests);
        if (hit) InterlockedAdd(sHits, 1u);
    }
    GroupMemoryBarrierWithGroupSync();

    if (localIdx == 0u) {
        InterlockedAdd(gStats[0], sNodes);
        InterlockedAdd(gStats[1], sBoxes);
        InterlockedAdd(gStats[2], sTris);
        InterlockedAdd(gStats[3], sHits);
    }
}
