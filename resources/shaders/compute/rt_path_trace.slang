// resources/shaders/compute/rt_path_trace.slang (Vulkan / Slang)
// 渐进式路径追踪：迭代路径循环+次级射线+蒙特卡洛积分+ HDR累积+
// 漫反射贴图采样（纹理数组+ alpha裁剪）+显式直接光采样+ Russian Roulette + NRD输入。
// 绑定约定与include/graphics/rt_gbuffer.h / rt_path_tracer.cpp保持一致。

struct GpuMaterial {
    float3 diffuse;
    float opacity;
    float3 specular;
    float shininess;
    float3 emission;
    uint diffuseTexture;
};

struct GpuLight {
    float4 positionType;
    float4 direction;
    float4 colorIntensity;
    float4 attenuation;
    float4 spot;
    float4 areaRight;
    float4 areaUp;
};

struct PtParamsUBO {
    float3 uCamPos;
    float3 uCamRight;
    float3 uCamUp;
    float3 uCamFront;
    float uTanHalfFovY;
    float uAspect;
    float uTMax;
    float2 uResolution;
    int uSampleIndex;
    int uSamplesPerFrame;
    int uMaxDepth;
    int uMaterialCount;
    int uLightCount;
    int uEnableDirectLighting;
    int uEnableRR;
    int uRRStartDepth;
    float3 uEnvSky;
    float3 uEnvGround;
    float2 uJitter;
    float2 uJitterPrev;
    float uDenoisingRange;
    column_major float4x4 uWorldToView;
    column_major float4x4 uWorldToViewPrev;
    column_major float4x4 uWorldToClip;
    column_major float4x4 uWorldToClipPrev;
    uint uFrameIndex;
};

[[vk::binding(0, 0)]] StructuredBuffer<float4> gTLASNodes;
[[vk::binding(1, 0)]] StructuredBuffer<uint4> gInstances;
[[vk::binding(2, 0)]] StructuredBuffer<float4> gBLASNodes;
[[vk::binding(3, 0)]] StructuredBuffer<float4> gTris;
[[vk::binding(4, 0)]] StructuredBuffer<float2> gUVs;
[[vk::binding(5, 0)]] StructuredBuffer<GpuMaterial> gMaterials;
[[vk::binding(6, 0)]] StructuredBuffer<GpuLight> gLights;
[[vk::binding(14, 0)]] StructuredBuffer<float4> gNormals;

[[vk::binding(7, 0)]] Sampler2DArray<float4> uTextures;
[[vk::binding(8, 0), vk::image_format("rgba32f")]] RWTexture2D<float4> gAccum;
[[vk::binding(9, 0), vk::image_format("rgb10a2")]] RWTexture2D<float4> gGbufNormalRoughness;
[[vk::binding(10, 0), vk::image_format("r32f")]] RWTexture2D<float> gGbufViewZ;
[[vk::binding(11, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> gGbufMotion;
[[vk::binding(12, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> gGbufAlbedo;
[[vk::binding(15, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> gNrdDiffuse;
[[vk::binding(16, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> gNrdSpecular;
[[vk::binding(17, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> gNrdEmission;
// DLSS Ray Reconstruction引导缓冲（每帧主命中写入；格式/语义对齐NGX DLSSD约定；非AI模式照常写入，开销很小）：
//   color          RGBA16F当前帧线性HDR辐射度（spp平均）
//   diffuseAlbedo  RGBA16F漫反射反照率（线性；天空/未命中写入0.5合法占位，避免零值引导伪影）
//   specularAlbedo RGBA16F镜面反照率（线性；天空写0.5占位）
//   normalRough  RGBA16F世界空间归一化法线rgb +粗糙度a（Roughness_Mode_Packed；天空用-rayDir/0.5）
//   depth          R32F正view-space线性深度（天空65504）
//   motion         RG16F像素空间运动向量（prevUV-curUV，含当前抖动-jitter，y向下）
//   specHitDist    R32F镜面首段命中距离
[[vk::binding(20, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> gDlssColor;
[[vk::binding(21, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> gDlssDiffuseAlbedo;
[[vk::binding(22, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> gDlssSpecularAlbedo;
[[vk::binding(23, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> gDlssNormalRoughness;
[[vk::binding(24, 0), vk::image_format("r32f")]] RWTexture2D<float> gDlssDepth;
[[vk::binding(25, 0), vk::image_format("rg16f")]] RWTexture2D<float2> gDlssMotion;
[[vk::binding(26, 0), vk::image_format("r32f")]] RWTexture2D<float> gDlssSpecHitDist;
// 动态实例运动矩阵（StructuredBuffer<float4>，每实例4个vec4 =列主序mat4，prevFromCur = M_prev * inverse(M_cur)）：
// 同一快照内为单位阵；快照切换帧由主机按相邻TLAS快照的实例矩阵计算并上传（TLASBuffer::GetTransitionMotion）。
[[vk::binding(18, 0)]] StructuredBuffer<float4> gInstanceMotion;
#if HW_RT
// 硬件光追变体：场景TLAS（VK_KHR_ray_query）。软件变体不声明该绑定（布局中按设备能力可选）。
[[vk::binding(19, 0)]] RaytracingAccelerationStructure gSceneAS;
#endif

[[vk::binding(13, 0)]] ConstantBuffer<PtParamsUBO> U;

#define uCamPos              U.uCamPos
#define uCamRight            U.uCamRight
#define uCamUp               U.uCamUp
#define uCamFront            U.uCamFront
#define uTanHalfFovY         U.uTanHalfFovY
#define uAspect              U.uAspect
#define uTMax                U.uTMax
#define uResolution          U.uResolution
#define uSampleIndex         U.uSampleIndex
#define uSamplesPerFrame     U.uSamplesPerFrame
#define uMaxDepth            U.uMaxDepth
#define uMaterialCount       U.uMaterialCount
#define uLightCount          U.uLightCount
#define uEnableDirectLighting U.uEnableDirectLighting
#define uEnableRR            U.uEnableRR
#define uRRStartDepth        U.uRRStartDepth
#define uEnvSky              U.uEnvSky
#define uEnvGround           U.uEnvGround
#define uJitter              U.uJitter
#define uDenoisingRange      U.uDenoisingRange
#define uWorldToView         U.uWorldToView
#define uWorldToViewPrev     U.uWorldToViewPrev
#define uWorldToClip         U.uWorldToClip
#define uWorldToClipPrev     U.uWorldToClipPrev
#define uFrameIndex          U.uFrameIndex

static const uint  LEAF_FLAG = 0x80000000u;
static const uint  TRI_MASK  = 0x00FFFFFFu;
static const int   STACK_CAP = 64;
static const int   TLAS_STACK_CAP = 48;
static const float T_MIN     = 1e-4;
static const float FAR_DIST  = 1e30;
static const float PI        = 3.14159265358979323846;
static const float INV_PI    = 0.31830988618379067154;
static const float TWO_PI    = 6.28318530717958647692;
static const float INV_TWO_PI = 0.15915494309189533577;
static const float SURFACE_BIAS = 1e-3;
static const float ALPHA_CUTOFF = 0.1;

bool IsBadScalar(float x) { return isnan(x) || isinf(x); }
bool AnyBad(float3 v) { return IsBadScalar(v.x) || IsBadScalar(v.y) || IsBadScalar(v.z); }

uint PCGHash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float Rand(inout uint state) {
    state = PCGHash(state);
    return float(state) * (1.0 / 4294967296.0);
}

uint MakeSeed(uint2 pixel, uint sampleIndex) {
    uint h = PCGHash(pixel.x + 0x9e3779b9u * (pixel.y + 1u));
    return PCGHash(h ^ (sampleIndex * 0x85ebca6bu));
}

float3 SafeInvDir(float3 d) {
    float3 s = float3(
        d.x >= 0.0 ? max(d.x, 1e-8) : min(d.x, -1e-8),
        d.y >= 0.0 ? max(d.y, 1e-8) : min(d.y, -1e-8),
        d.z >= 0.0 ? max(d.z, 1e-8) : min(d.z, -1e-8)
    );
    return 1.0 / s;
}

void BuildONB(float3 n, out float3 t, out float3 b) {
    const float3 up = abs(n.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

struct HitInfo {
    float t;
    float3 normal;     // 插值（或自定义）平滑法线，已按几何表面朝向摆正
    float3 geoNormal;  // 三角形几何面法线（按原始绕序）
    uint material;
    float2 uv;
    uint instance; // TLAS实例下标（gInstances / gInstanceMotion的下标），动态物体运动向量用
};

float MaterialAlpha(uint material, float2 uv) {
    if (int(material) >= uMaterialCount) return 1.0;
    const GpuMaterial m = gMaterials[material];
    if (m.diffuseTexture == 0u) return 1.0;
    return uTextures.SampleLevel(float3(uv, float(m.diffuseTexture)), 0).a;
}

#if !HW_RT
bool TraceScene(float3 ro, float3 rd, float tMax, bool anyHit, bool alphaTest, out HitInfo hit) {
    hit.t = tMax;
    hit.normal = float3(0.0, 0.0, 0.0);
    hit.geoNormal = float3(0.0, 0.0, 0.0);
    hit.material = 0u;
    hit.uv = float2(0.0, 0.0);
    hit.instance = 0u;
    bool found = false;

    const float3 invDir = SafeInvDir(rd);

    uint tstack[TLAS_STACK_CAP];
    int tsp = 0;
    uint tref = 0u;

    while (true) {
        if ((tref & LEAF_FLAG) != 0u) {
            const uint instIdx = tref & 0x7FFFFFFFu;
            const uint4 inst = gInstances[instIdx];
            const uint nodeOff = inst.x;
            const uint triOff  = inst.y;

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

                        const float3 pvec = cross(rd, e2);
                        const float det = dot(e1, pvec);
                        if (abs(det) < 1e-8) continue;
                        const float invDet = 1.0 / det;

                        const float3 tvec = ro - v0;
                        const float baryU = dot(tvec, pvec) * invDet;
                        if (baryU < 0.0 || baryU > 1.0) continue;

                        const float3 qvec = cross(tvec, e1);
                        const float baryV = dot(rd, qvec) * invDet;
                        if (baryV < 0.0 || baryU + baryV > 1.0) continue;

                        const float t = dot(e2, qvec) * invDet;
                        if (t > T_MIN && t < hit.t) {
                            const float baryW = 1.0 - baryU - baryV;
                            const float2 uv = gUVs[base].xy * baryW
                                              + gUVs[base + 1u].xy * baryU
                                              + gUVs[base + 2u].xy * baryV;
                            const uint mi = asuint(gTris[base + 1u].w);
                            if (alphaTest && MaterialAlpha(mi, uv) < ALPHA_CUTOFF) continue;

                            const float3 geoN = normalize(cross(e1, e2));
                            const float3 interpN = gNormals[base].xyz * baryW
                                                 + gNormals[base + 1u].xyz * baryU
                                                 + gNormals[base + 2u].xyz * baryV;
                            hit.t = t;
                            hit.normal = dot(interpN, interpN) > 1e-12 ? normalize(interpN) : geoN;
                            hit.geoNormal = geoN;
                            hit.material = mi;
                            hit.uv = uv;
                            hit.instance = instIdx;
                            if (anyHit) return true;
                            found = true;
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
                const uint leftRef  = asuint(nl0.w);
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
                if (tmaxA >= tminA && tminA < hit.t && tmaxA >= 0.0) dist1 = tminA;
                if (tmaxB >= tminB && tminB < hit.t && tmaxB >= 0.0) dist2 = tminB;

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

        const uint nb = tref * 4u;
        const float4 nl0 = gTLASNodes[nb + 0u];
        const float4 nl1 = gTLASNodes[nb + 1u];
        const float4 nr0 = gTLASNodes[nb + 2u];
        const float4 nr1 = gTLASNodes[nb + 3u];
        const uint leftRef  = asuint(nl0.w);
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
        if (tmaxA >= tminA && tminA < hit.t && tmaxA >= 0.0) dist1 = tminA;
        if (tmaxB >= tminB && tminB < hit.t && tmaxB >= 0.0) dist2 = tminB;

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
    return found;
}

bool IntersectScene(float3 ro, float3 rd, float tMax, out HitInfo hit) {
    return TraceScene(ro, rd, tMax, false, true, hit);
}

bool OccludedScene(float3 ro, float3 rd, float tMax) {
    HitInfo ignored;
    return TraceScene(ro, rd, tMax, true, true, ignored);
}
#else
// ----------------硬件光线追踪（VK_KHR_ray_query）：由RT Core遍历GPU构建的TLAS/BLAS ----------------
// 加速结构几何标记为不透明：硬件直接返回最近命中；随后按材质贴图alpha裁切，
// 透明命中时从t+eps继续重发同一射线（最多32层），保证alpha裁切下仍取最近可见表面。
// 实例CustomIndex = TLAS实例号（与gInstances / gInstanceMotion下标一致）；
// PrimitiveIndex为实例BLAS内三角形号，全局三角形槽位= gInstances[inst].y + prim。
bool QueryScene(float3 ro, float3 rd, float tMax, bool anyHit, out HitInfo hit) {
    hit.t = tMax;
    hit.normal = float3(0.0, 0.0, 0.0);
    hit.geoNormal = float3(0.0, 0.0, 0.0);
    hit.material = 0u;
    hit.uv = float2(0.0, 0.0);
    hit.instance = 0u;

    RayDesc ray;
    ray.Origin = ro;
    ray.Direction = rd;
    ray.TMin = T_MIN;
    ray.TMax = tMax;

    float tMin = T_MIN;
    for (int iter = 0; iter < 32; ++iter) {
        ray.TMin = tMin;
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(gSceneAS, RAY_FLAG_NONE, 0xFFu, ray);
        while (q.Proceed()) {
            // 不透明几何不应产生候选；若驱动返回候选则直接提交以结束本次查询
            q.CommitNonOpaqueTriangleHit();
        }
        if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;

        const float tHit = q.CommittedRayT();
        const uint inst = q.CommittedInstanceID();
        const uint prim = q.CommittedPrimitiveIndex();
        const uint triOff = gInstances[inst].y;
        const uint base = (triOff + prim) * 3u;
        const float2 bary = q.CommittedTriangleBarycentrics();
        const float baryW = 1.0 - bary.x - bary.y;
        const float2 uv = gUVs[base].xy * baryW
                          + gUVs[base + 1u].xy * bary.x
                          + gUVs[base + 2u].xy * bary.y;
        const uint mi = asuint(gTris[base + 1u].w);
        if (MaterialAlpha(mi, uv) < ALPHA_CUTOFF) {
            tMin = tHit + max(1e-4f, tHit * 1e-5f); // 透明：跳过该层继续
            if (tMin >= tMax) return false;
            continue;
        }

        hit.t = tHit;
        hit.uv = uv;
        hit.material = mi;
        hit.instance = inst;
        if (anyHit) return true;

        const float3 e1 = gTris[base + 1u].xyz;
        const float3 e2 = gTris[base + 2u].xyz;
        const float3 geoN = normalize(cross(e1, e2));
        const float3 interpN = gNormals[base].xyz * baryW
                             + gNormals[base + 1u].xyz * bary.x
                             + gNormals[base + 2u].xyz * bary.y;
        hit.normal = dot(interpN, interpN) > 1e-12 ? normalize(interpN) : geoN;
        hit.geoNormal = geoN;
        return true;
    }
    return false;
}

bool IntersectScene(float3 ro, float3 rd, float tMax, out HitInfo hit) {
    return QueryScene(ro, rd, tMax, false, hit);
}

bool OccludedScene(float3 ro, float3 rd, float tMax) {
    HitInfo ignored;
    return QueryScene(ro, rd, tMax, true, ignored);
}
#endif

// 命中点法线定向：
// -正反面与几何偏移一律依据三角形几何法线Ng（垂直于真实平面），不再用平滑/自定义法线判断；
//   二次元模型常有被刻意弯折的自定义法线，轮廓处平滑法线会越过与视线垂直的方向，
//   若按dot(N,rd)翻转会把整片法线翻到模型内侧：N·L归零且二次射线全部射入体内，形成
//   贴边的纯黑楔形块。
// -平滑法线只保留在几何表面的同一半球内（自定义弯折得以保留），用于NEE/BRDF方向。
void OrientHitNormals(float3 interpN, float3 geoN, float3 rd, out float3 N, out float3 Ng) {
    Ng = normalize(geoN);
    if (dot(Ng, rd) > 0.0) Ng = -Ng;
    const float len2 = dot(interpN, interpN);
    N = len2 > 1e-12 ? interpN * rsqrt(len2) : Ng;
    if (dot(N, Ng) < 0.0) N = -N;
}

float3 EnvironmentRadiance(float3 rd) {
    const float h = clamp(rd.y * 0.5 + 0.5, 0.0, 1.0);
    return lerp(uEnvGround, uEnvSky, h);
}

float3 MaterialAlbedo(GpuMaterial mat, float2 uv) {
    if (mat.diffuseTexture != 0u) {
        return max(uTextures.SampleLevel(float3(uv, float(mat.diffuseTexture)), 0).rgb, float3(0.0, 0.0, 0.0));
    }
    return max(mat.diffuse, float3(0.0, 0.0, 0.0));
}

static const float3  GBUF_LUM = float3(0.2126, 0.7152, 0.0722);
static const float GBUF_MIN_ROUGHNESS = 1.5 / 512.0;
static const float GBUF_MISS_VIEWZ_SCALE = 2.0;

float MaterialRoughness(GpuMaterial mat) {
    const float n = max(mat.shininess, 1.0);
    return clamp(sqrt(2.0 / (n + 2.0)), GBUF_MIN_ROUGHNESS, 1.0);
}

uint MaterialID(GpuMaterial mat) {
    const float lumD = dot(max(mat.diffuse, float3(0.0, 0.0, 0.0)), GBUF_LUM);
    const float lumS = dot(max(mat.specular, float3(0.0, 0.0, 0.0)), GBUF_LUM);
    const float lumE = dot(max(mat.emission, float3(0.0, 0.0, 0.0)), GBUF_LUM);
    if (lumE > 0.05 && lumE > 2.0 * max(lumD, lumS)) return 3u;
    if (mat.opacity < 0.999) return 2u;
    if (lumS > 0.1 && lumD < 0.05) return 1u;
    return 0u;
}

float4 PackNormalRoughness(float3 N, float roughness, uint materialID) {
    float3 n = normalize(N);
    const float l1 = abs(n.x) + abs(n.y) + abs(n.z);
    n /= max(l1, 1e-8);
    const float a = n.x * 0.5;
    const float b = n.y * 0.5 + 0.5;
    const float2 xy = float2(a + b, b - a);
    const float r = max(clamp(roughness, 0.0, 1.0), GBUF_MIN_ROUGHNESS);
    const float sz = (n.z < 0.0) ? -r : r;
    const float z = sz * 0.5 + 0.5;
    return float4(xy, z, clamp(float(materialID) / 3.0, 0.0, 1.0));
}

struct PrimaryHit {
    bool  hit;
    float t;
    float3 position;
    float3 normal;
    float3 albedo;
    float roughness;
    uint  materialID;
    uint  instance; // 主命中所在TLAS实例（动态物体运动向量用）
    float3 specular; // 主材质镜面反照率引导（DLSS RR）
};

void WriteGBuffer(int2 pixel, PrimaryHit p, float3 rd) {
    const float3 worldPos = p.position;
    const float viewZ = mul(uWorldToView, float4(worldPos, 1.0)).z;

    // 动态物体：把当前命中点经prevFromCur = M_prev * inverse(M_cur)还原为上一帧世界坐标，
    // 再由上一帧相机投影得到上一帧像素位置与viewZ；静态物体/天空的矩阵为单位阵，退化为原逻辑。
    float3 prevWorldPos = worldPos;
    if (p.hit) {
        const uint base = p.instance * 4u;
        const float4 c0 = gInstanceMotion[base + 0u];
        const float4 c1 = gInstanceMotion[base + 1u];
        const float4 c2 = gInstanceMotion[base + 2u];
        const float4 c3 = gInstanceMotion[base + 3u];
        prevWorldPos = c0.xyz * worldPos.x + c1.xyz * worldPos.y + c2.xyz * worldPos.z + c3.xyz;
    }
    const float viewZPrev = mul(uWorldToViewPrev, float4(prevWorldPos, 1.0)).z;

    const float4 clipCur = mul(uWorldToClip, float4(worldPos, 1.0));
    const float4 clipPrev = mul(uWorldToClipPrev, float4(prevWorldPos, 1.0));
    const float2 uvCur = (clipCur.w > 1e-6)
                             ? (clipCur.xy / clipCur.w) * float2(0.5, -0.5) + 0.5
                             : float2(2.0, 2.0);
    const float2 uvPrev = (clipPrev.w > 1e-6)
                              ? (clipPrev.xy / clipPrev.w) * float2(0.5, -0.5) + 0.5
                              : float2(2.0, 2.0);
    const float2 mvPix = p.hit ? (uvPrev - uvCur) * uResolution : float2(0.0, 0.0);
    const float mvZ = p.hit ? (viewZ - viewZPrev) : 0.0;

    const float storedViewZ = p.hit ? viewZ
                                    : -GBUF_MISS_VIEWZ_SCALE * max(uDenoisingRange, 1.0);

    gGbufNormalRoughness[pixel] = PackNormalRoughness(p.normal, p.roughness, p.materialID);
    gGbufViewZ[pixel] = storedViewZ;
    gGbufMotion[pixel] = float4(mvPix, mvZ, 0.0);
    gGbufAlbedo[pixel] = float4(p.albedo, p.hit ? 1.0 : 0.0);

    // DLSS RR引导：深度（正值view-space）、法线+粗糙度、运动向量（天空按无穷远点随相机旋转）
    gDlssDepth[pixel] = p.hit ? max(-viewZ, 0.0001) : 65504.0;
    gDlssNormalRoughness[pixel] = p.hit
        ? float4(normalize(p.normal), clamp(p.roughness, 0.0, 1.0))
        : float4(normalize(-rd), 0.5);
    float2 mvGuide = mvPix;
    if (!p.hit) {
        const float4 clipInf = mul(uWorldToClipPrev, float4(rd, 0.0));
        const float2 uvInf = (clipInf.w > 1e-6)
                                 ? (clipInf.xy / clipInf.w) * float2(0.5, -0.5) + 0.5
                                 : float2(2.0, 2.0);
        const float2 uvCenter = (float2(pixel) + 0.5) / uResolution;
        mvGuide = (uvInf - uvCenter) * uResolution;
    }
    // 运动向量：uvCur来自抖动后的主射线命中点，未抖动投影下已对应(pixel + 0.5 + jitter)，
    // 因此表面命中的mvPix已含-jitter（与官方路径追踪样例calculateMotionVector一致），
    // 不可再减一次uJitter；天空w=0的投影不含当前抖动，才需要显式减uJitter。
    gDlssMotion[pixel] = p.hit ? mvPix : (mvGuide - uJitter);
}

static const float3  NRD_HITDIST_PARAMS = float3(3.0, 0.1, 20.0);
static const float NRD_FP16_MAX = 65504.0;
static const float NRD_LOBE_TOLERANCE = 0.005;
static const float NRD_LOBE_MIN_PROB = 0.25;
static const float NRD_LOBE_MAX_PROB = 0.75;
static const float NRD_BOUNCE_HITDIST_MISS = 1e6;
static const float RADIANCE_CLAMP = 32.0;
static const float EMISSION_CLAMP = 1024.0;
static const float NRD_ALBEDO_DEMOD_MIN = 0.0625;

static const int BAYER4X4[16] = {
     0,  8,  2, 10,
    12,  4, 14,  6,
     3, 11,  1,  9,
    15,  7, 13,  5
};

float Bayer4x4(int2 p) {
    return (float(BAYER4X4[(p.y & 3) * 4 + (p.x & 3)]) + 0.5) / 16.0;
}

float Weyl1D(uint frameIndex) {
    return frac(0.5 + float(frameIndex) * 0.3779644730092272);
}

float GetClampedDiffuseProbability(float3 albedo, float3 specular) {
    const float lumD = dot(albedo, GBUF_LUM);
    const float lumS = dot(specular, GBUF_LUM);
    const float total = lumD + lumS;
    if (total <= 1e-8) return 1.0;
    const float raw = lumD / total;
    if (raw < NRD_LOBE_TOLERANCE) return 0.0;
    if (raw > 1.0 - NRD_LOBE_TOLERANCE) return 1.0;
    return clamp(raw, NRD_LOBE_MIN_PROB, NRD_LOBE_MAX_PROB);
}

float SpecMagicCurve(float roughness, float power) {
    float f = 1.0 - exp2(-200.0 * roughness * roughness);
    f *= pow(clamp(roughness, 0.0, 1.0), power);
    return f;
}

float NormHitDist(float hitDist, float viewZ, float roughness) {
    const float smc = SpecMagicCurve(roughness, 0.5);
    const float denom = (NRD_HITDIST_PARAMS.x + abs(viewZ) * NRD_HITDIST_PARAMS.y)
                      * lerp(NRD_HITDIST_PARAMS.z, 1.0, smc);
    return clamp(hitDist / max(denom, 1e-4), 0.0, 1.0);
}

float3 LinearToYCoCg(float3 color) {
    return float3(dot(color, float3(0.25, 0.5, 0.25)),
                  dot(color, float3(0.5, 0.0, -0.5)),
                  dot(color, float3(-0.25, 0.5, -0.25)));
}

float4 PackNrdRadianceHitDist(float3 radiance, float normHitDist) {
    radiance = AnyBad(radiance)
                   ? float3(0.0, 0.0, 0.0) : clamp(radiance, float3(0.0, 0.0, 0.0), float3(NRD_FP16_MAX, NRD_FP16_MAX, NRD_FP16_MAX));
    const float hd = (IsBadScalar(normHitDist))
                         ? 0.0 : clamp(normHitDist, 0.0, 1.0);
    return float4(LinearToYCoCg(radiance), hd);
}

float SpecularLobe(float3 wi, float3 R, float nExp) {
    return (nExp + 1.0) * INV_TWO_PI * pow(max(dot(wi, R), 0.0), nExp);
}

float3 SampleDirectLight(float3 hitPos, float3 N, float3 Ng, float3 V, float3 R, float nExp,
                         float3 albedo, float3 specular, int lobeMode, inout uint rng) {
    if (uEnableDirectLighting == 0 || uLightCount <= 0) return float3(0.0, 0.0, 0.0);

    const int idx = min(int(Rand(rng) * float(uLightCount)), uLightCount - 1);
    const GpuLight L = gLights[idx];
    const int type = int(L.positionType.w);

    float3 wi = float3(0.0, 0.0, 0.0);
    float3 Le = float3(0.0, 0.0, 0.0);
    float lightDist = uTMax;
    float lightPdf = 1.0;
    bool valid = false;

    if (type == 0) {
        const float3 d = L.direction.xyz;
        const float dl = length(d);
        if (dl > 1e-8) {
            wi = -d / dl;
            Le = L.colorIntensity.rgb;
            valid = true;
        }
    } else if (type == 1 || type == 2) {
        const float3 toLight = L.positionType.xyz - hitPos;
        const float d2 = dot(toLight, toLight);
        if (d2 > 1e-8) {
            const float d = sqrt(d2);
            wi = toLight / d;
            const float atten = 1.0 / max(L.attenuation.x + L.attenuation.y * d + L.attenuation.z * d2, 1e-4);
            float spotFactor = 1.0;
            if (type == 2) {
                const float3 sd = L.direction.xyz;
                const float sdl = length(sd);
                if (sdl > 1e-8) {
                    const float theta = dot(wi, -sd / sdl);
                    const float eps = max(L.spot.x - L.spot.y, 1e-4);
                    spotFactor = clamp((theta - L.spot.y) / eps, 0.0, 1.0);
                } else {
                    spotFactor = 0.0;
                }
            }
            if (spotFactor > 0.0) {
                Le = L.colorIntensity.rgb * (atten * spotFactor);
                lightDist = d;
                valid = true;
            }
        }
    } else if (type == 3) {
        const float3 right = L.areaRight.xyz;
        const float3 up = L.areaUp.xyz;
        const float hw = L.areaRight.w;
        const float hh = L.areaUp.w;
        const float area = 4.0 * hw * hh;
        if (area > 1e-8) {
            const float2 ruv = float2(Rand(rng), Rand(rng)) * 2.0 - 1.0;
            const float3 p = L.positionType.xyz + right * (ruv.x * hw) + up * (ruv.y * hh);
            const float3 toLight = p - hitPos;
            const float d2 = dot(toLight, toLight);
            if (d2 > 1e-8) {
                const float d = sqrt(d2);
                wi = toLight / d;
                const float3 nL = cross(right, up);
                const float nl = length(nL);
                const float cosL = nl > 1e-8 ? abs(dot(nL / nl, wi)) : 1.0;
                if (cosL > 1e-4) {
                    Le = L.colorIntensity.rgb;
                    lightDist = d;
                    lightPdf = d2 / (area * cosL);
                    valid = true;
                }
            }
        }
    }

    if (!valid) return float3(0.0, 0.0, 0.0);
    const float ndl = dot(N, wi);
    if (ndl <= 0.0) return float3(0.0, 0.0, 0.0);

    // 阴影射线起点沿几何法线偏移：自定义平滑法线弯折时沿N偏移可能钻进相邻面/体内
    const float3 shadowOrigin = hitPos + Ng * (SURFACE_BIAS * 2.0);
    const float shadowMax = lightDist - max(SURFACE_BIAS * 4.0, lightDist * 1e-4);
    if (shadowMax <= 1e-4 || OccludedScene(shadowOrigin, wi, shadowMax)) return float3(0.0, 0.0, 0.0);

    float3 f = float3(0.0, 0.0, 0.0);
    if (lobeMode != 2) f += albedo * INV_PI;
    if (lobeMode != 1) f += specular * SpecularLobe(wi, R, nExp);
    const float selectionPdf = 1.0 / float(uLightCount);
    const float totalPdf = max(lightPdf * selectionPdf, 1e-8);
    return (f * Le) * (ndl / totalPdf);
}

struct SplitPathResult {
    bool  sky;
    bool  lobeSelected;
    bool  isDiffuse;
    float normHitDist;
    float rawSpecHitDist; // 镜面瓣首段命中距离（世界空间；未追踪/天空=65504，漫反射瓣=0）
    float3 diffuse;
    float3 specular;
    float3 emission;
};

SplitPathResult TracePath(float3 ro, float3 rd, inout uint rng, bool firstSample, int2 pixel,
                          out PrimaryHit primary) {
    SplitPathResult res;
    res.sky = false;
    res.lobeSelected = false;
    res.isDiffuse = true;
    res.normHitDist = 0.0;
    res.rawSpecHitDist = 0.0;
    res.diffuse = float3(0.0, 0.0, 0.0);
    res.specular = float3(0.0, 0.0, 0.0);
    res.emission = float3(0.0, 0.0, 0.0);

    primary.hit = false;
    primary.t = uTMax;
    primary.position = ro + rd * uTMax;
    primary.normal = float3(0.0, 0.0, 1.0);
    primary.albedo = float3(0.0, 0.0, 0.0);
    primary.roughness = 1.0;
    primary.materialID = 0u;
    primary.instance = 0u;
    primary.specular = float3(0.0, 0.0, 0.0);

    HitInfo hit0;
    if (!IntersectScene(ro, rd, uTMax, hit0)) {
        res.sky = true;
        res.emission = max(EnvironmentRadiance(rd), float3(0.0, 0.0, 0.0));
        return res;
    }

    const float3 hitPos = ro + rd * hit0.t;
    if (uMaterialCount <= 0) return res;
    const uint mi = (int(hit0.material) < uMaterialCount) ? hit0.material : 0u;
    const GpuMaterial mat = gMaterials[mi];
    const float3 albedo = MaterialAlbedo(mat, hit0.uv);
    const float3 specular = max(mat.specular, float3(0.0, 0.0, 0.0));
    res.emission = max(mat.emission, float3(0.0, 0.0, 0.0));

    float3 N, Ng;
    OrientHitNormals(hit0.normal, hit0.geoNormal, rd, N, Ng);

    if (firstSample) {
        primary.hit = true;
        primary.t = hit0.t;
        primary.position = hitPos;
        primary.normal = N;
        primary.albedo = albedo;
        primary.roughness = MaterialRoughness(mat);
        primary.materialID = MaterialID(mat);
        primary.instance = hit0.instance;
        primary.specular = clamp(specular, float3(0.0, 0.0, 0.0), float3(1.0, 1.0, 1.0));
    }

    const float lumD = dot(albedo, GBUF_LUM);
    const float lumS = dot(specular, GBUF_LUM);
    if (lumD + lumS <= 1e-8) return res;

    const float3 V = -rd;
    const float nExp = max(mat.shininess, 1.0);
    const float3 R = reflect(-V, N);
    const float primaryViewZ = mul(uWorldToView, float4(hitPos, 1.0)).z;

    const float pDiffuse = GetClampedDiffuseProbability(albedo, specular);
    float rnd;
    if (firstSample) rnd = frac(Bayer4x4(pixel) + Weyl1D(uFrameIndex));
    else rnd = Rand(rng);
    const bool isDiffuse = rnd < pDiffuse;
    const float selectProb = isDiffuse ? pDiffuse : (1.0 - pDiffuse);
    if (selectProb <= 1e-6) return res;
    res.lobeSelected = true;
    res.isDiffuse = isDiffuse;

    float3 radiance = float3(0.0, 0.0, 0.0);

    radiance += SampleDirectLight(hitPos, N, Ng, V, R, nExp, albedo, specular,
                                  isDiffuse ? 1 : 2, rng);

    const int depthLimit = clamp(uMaxDepth, 1, 64);
    if (depthLimit <= 1) {
        const float3 chan = radiance / selectProb;
        res.normHitDist = 1.0;
        if (isDiffuse) res.diffuse = chan; else res.specular = chan;
        return res;
    }

    float3 wi;
    float3 throughput;
    if (isDiffuse) {
        const float u1 = Rand(rng);
        const float u2 = Rand(rng);
        const float r = sqrt(u1);
        const float phi = TWO_PI * u2;
        float3 T, B;
        BuildONB(N, T, B);
        wi = normalize(T * (r * cos(phi)) + B * (r * sin(phi)) + N * sqrt(max(0.0, 1.0 - u1)));
        throughput = albedo;
    } else {
        const float u1 = Rand(rng);
        const float u2 = Rand(rng);
        const float cosA = pow(u1, 1.0 / (nExp + 1.0));
        const float sinA = sqrt(max(0.0, 1.0 - cosA * cosA));
        const float phi = TWO_PI * u2;
        float3 T, B;
        BuildONB(R, T, B);
        wi = normalize(T * (sinA * cos(phi)) + B * (sinA * sin(phi)) + R * cosA);
        const float cosTheta = dot(N, wi);
        if (cosTheta <= 1e-6) {
            const float3 chan = radiance / selectProb;
            res.normHitDist = 0.0;
            res.specular = chan;
            return res;
        }
        throughput = specular * cosTheta;
    }

    if (uEnableRR != 0 && uRRStartDepth <= 0) {
        const float pSurvive = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.05, 0.95);
        if (Rand(rng) >= pSurvive) {
            const float3 chan = radiance / selectProb;
            res.normHitDist = 1.0;
            if (isDiffuse) res.diffuse = chan; else res.specular = chan;
            return res;
        }
        throughput /= pSurvive;
    }

    float rawHitDist = NRD_BOUNCE_HITDIST_MISS;
    ro = hitPos + Ng * SURFACE_BIAS;
    rd = wi;

    for (int depth = 1; depth < depthLimit; ++depth) {
        HitInfo h2;
        if (!IntersectScene(ro, rd, uTMax, h2)) {
            radiance += throughput * EnvironmentRadiance(rd);
            break;
        }
        if (depth == 1) rawHitDist = h2.t;

        const float3 hp = ro + rd * h2.t;
        uint mi2 = h2.material;
        if (int(mi2) >= uMaterialCount) mi2 = 0u;
        const GpuMaterial matNext = gMaterials[mi2];
        const float3 emissionNext = max(matNext.emission, float3(0.0, 0.0, 0.0));
        const float3 albedo2 = MaterialAlbedo(matNext, h2.uv);
        const float3 specular2 = max(matNext.specular, float3(0.0, 0.0, 0.0));

        radiance += throughput * emissionNext;

        float3 N2, Ng2;
        OrientHitNormals(h2.normal, h2.geoNormal, rd, N2, Ng2);
        const float3 V2 = -rd;
        const float nExp2 = max(matNext.shininess, 1.0);
        const float3 R2 = reflect(-V2, N2);

        radiance += throughput * SampleDirectLight(hp, N2, Ng2, V2, R2, nExp2, albedo2, specular2, 0, rng);

        if (depth + 1 >= depthLimit) break;

        const float lumD2 = dot(albedo2, GBUF_LUM);
        const float lumS2 = dot(specular2, GBUF_LUM);
        if (lumD2 + lumS2 <= 1e-8) break;

        const float pD2 = lumD2 / (lumD2 + lumS2);
        const float pS2 = 1.0 - pD2;

        float3 wi2;
        if (Rand(rng) >= pS2) {
            const float u1 = Rand(rng);
            const float u2 = Rand(rng);
            const float r = sqrt(u1);
            const float phi = TWO_PI * u2;
            float3 T, B;
            BuildONB(N2, T, B);
            wi2 = normalize(T * (r * cos(phi)) + B * (r * sin(phi)) + N2 * sqrt(max(0.0, 1.0 - u1)));
        } else {
            const float u1 = Rand(rng);
            const float u2 = Rand(rng);
            const float cosA = pow(u1, 1.0 / (nExp2 + 1.0));
            const float sinA = sqrt(max(0.0, 1.0 - cosA * cosA));
            const float phi = TWO_PI * u2;
            float3 T, B;
            BuildONB(R2, T, B);
            wi2 = normalize(T * (sinA * cos(phi)) + B * (sinA * sin(phi)) + R2 * cosA);
        }

        const float cosTheta2 = dot(N2, wi2);
        if (cosTheta2 <= 1e-6) break;

        const float lobeS2 = SpecularLobe(wi2, R2, nExp2);
        const float pdfD2 = cosTheta2 * INV_PI;
        const float pdf2 = max(pD2 * pdfD2 + pS2 * lobeS2, 1e-8);
        const float3 f2 = albedo2 * INV_PI + specular2 * lobeS2;
        throughput *= f2 * (cosTheta2 / pdf2);

        if (uEnableRR != 0 && depth >= uRRStartDepth) {
            const float pSurvive = clamp(
                max(throughput.r, max(throughput.g, throughput.b)), 0.05, 0.95);
            if (Rand(rng) >= pSurvive) break;
            throughput /= pSurvive;
        }

        if (max(throughput.r, max(throughput.g, throughput.b)) < 1e-5) break;

        ro = hp + Ng2 * SURFACE_BIAS;
        rd = wi2;
    }

    const float3 channelRadiance = radiance / selectProb;
    const float roughnessForHit = isDiffuse ? 1.0 : MaterialRoughness(mat);
    res.normHitDist = NormHitDist(rawHitDist, primaryViewZ, roughnessForHit);
    res.rawSpecHitDist = isDiffuse ? 0.0
                                   : (rawHitDist >= NRD_BOUNCE_HITDIST_MISS * 0.5 ? 65504.0 : rawHitDist);
    if (isDiffuse) res.diffuse = channelRadiance; else res.specular = channelRadiance;
    return res;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    const uint2 gid = tid.xy;
    if (gid.x >= uint(uResolution.x) || gid.y >= uint(uResolution.y)) return;

    const int2 pixel = int2(gid);
    const int sampleCount = clamp(uSamplesPerFrame, 1, 32);

    float3 sampleSum = float3(0.0, 0.0, 0.0);
    for (int s = 0; s < sampleCount; ++s) {
        // 随机种子加入帧号：相机运动时uSampleIndex每帧被重置为0，若无帧号则所有运动帧
        // 每像素随机序列完全相同（噪声“冻结”在屏幕上），DLSS RR / NRD都无法在时域上消除，
        // 表现为跟随屏幕的固定噪点/残影；加入uFrameIndex后每帧噪声独立（静态渐进累积时两者同时递增仍唯一）。
        const uint sampleIdx = uint(uSampleIndex + s) + uFrameIndex * 7919u;
        uint rng = MakeSeed(gid, sampleIdx);
        float2 jitter = uJitter;
        if (s > 0) jitter = float2(Rand(rng), Rand(rng)) - 0.5;
        const float2 uv = (float2(gid) + 0.5 + jitter) / uResolution;
        const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
        const float3 rd = normalize(
            uCamFront
            + uCamRight * (ndc.x * uAspect * uTanHalfFovY)
            + uCamUp    * (ndc.y * uTanHalfFovY)
        );

        PrimaryHit primary;
        const SplitPathResult sp = TracePath(uCamPos, rd, rng, s == 0, pixel, primary);
        if (s == 0) {
            WriteGBuffer(pixel, primary, rd);
            // DLSS RR：漫反射/镜面反照率与镜面命中距离引导
            float3 albedoGuide;
            if (primary.hit) {
                albedoGuide = primary.albedo;
            } else {
                // 天空/未命中像素：DLSS RR引导使用合法占位（与官方样例一致），
                // 避免零法线/零反照率在平坦天空上产生网络伪影
                albedoGuide = float3(0.5, 0.5, 0.5);
            }
            gDlssDiffuseAlbedo[pixel] = float4(clamp(albedoGuide, float3(0.0, 0.0, 0.0), float3(1.0, 1.0, 1.0)), 1.0);
            gDlssSpecularAlbedo[pixel] = float4(primary.hit ? primary.specular : float3(0.5, 0.5, 0.5), 1.0);
            gDlssSpecHitDist[pixel] = max(sp.rawSpecHitDist, 0.0);

            float4 diffOut = float4(0.0, 0.0, 0.0, 0.0);
            float4 specOut = float4(0.0, 0.0, 0.0, 0.0);
            if (sp.lobeSelected) {
                float3 ch = sp.isDiffuse ? sp.diffuse : sp.specular;
                if (AnyBad(ch)) ch = float3(0.0, 0.0, 0.0);
                ch = clamp(ch, float3(0.0, 0.0, 0.0), float3(RADIANCE_CLAMP, RADIANCE_CLAMP, RADIANCE_CLAMP));
                if (sp.isDiffuse) {
                    const float3 demod = max(primary.albedo, float3(NRD_ALBEDO_DEMOD_MIN, NRD_ALBEDO_DEMOD_MIN, NRD_ALBEDO_DEMOD_MIN));
                    diffOut = PackNrdRadianceHitDist(ch / demod, sp.normHitDist);
                } else {
                    specOut = PackNrdRadianceHitDist(ch, sp.normHitDist);
                }
            }
            gNrdDiffuse[pixel] = diffOut;
            gNrdSpecular[pixel] = specOut;
            float3 em = sp.emission;
            if (AnyBad(em)) em = float3(0.0, 0.0, 0.0);
            gNrdEmission[pixel] = float4(clamp(em, float3(0.0, 0.0, 0.0), float3(EMISSION_CLAMP, EMISSION_CLAMP, EMISSION_CLAMP)),
                                         sp.sky ? 0.0 : 1.0);
        }

        float3 color = sp.diffuse + sp.specular + sp.emission;
        if (AnyBad(color)) color = float3(0.0, 0.0, 0.0);
        color = clamp(color, float3(0.0, 0.0, 0.0), float3(RADIANCE_CLAMP, RADIANCE_CLAMP, RADIANCE_CLAMP));
        sampleSum += color;
    }

    // DLSS RR颜色输入：仅当前帧的spp平均线性HDR辐射度（时域累积由DLSS RR自己完成）
    float3 frameAvg = sampleSum / float(sampleCount);
    if (AnyBad(frameAvg)) frameAvg = float3(0.0, 0.0, 0.0);
    gDlssColor[pixel] = float4(clamp(frameAvg, float3(0.0, 0.0, 0.0), float3(65504.0, 65504.0, 65504.0)), 1.0);

    float4 prev = gAccum[pixel];
    if (uSampleIndex == 0) {
        gAccum[pixel] = float4(sampleSum, float(sampleCount));
    } else {
        gAccum[pixel] = float4(prev.rgb + sampleSum, prev.a + float(sampleCount));
    }
}
