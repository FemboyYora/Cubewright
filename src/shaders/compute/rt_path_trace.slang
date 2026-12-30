// resources/shaders/compute/rt_path_trace.slang (Vulkan / Slang)
// 渐进式路径追踪：迭代路径循环+次级射线+蒙特卡洛积分+ HDR累积+
// 漫反射贴图采样（纹理数组+ alpha裁剪）+显式直接光采样+ Russian Roulette + NRD输入。
// 绑定约定与include/graphics/rt_gbuffer.h / rt_path_tracer.cpp保持一致。

struct GpuMaterial {
    float3 baseColor;
    float opacity;
    float3 specular;
    float roughness;
    float3 emission;
    float metallic;
    float3 transmission;
    float ior;
    float sheen;
    float sheenRoughness;
    float clearcoat;
    float clearcoatRoughness;
    float anisotropy;
    float anisotropyRotation;
    float fur;
    uint diffuseTexture;   // map_Kd
    uint specularTexture;  // map_Ks
    uint normalTexture;    // map_Bump（bit31=灰度高程图；bit30=法线图RGB+alpha高程）
    uint opacityTexture;   // map_d
    uint ambientTexture;   // map_Ka
    uint reflectionTexture;// map_refl
    uint roughnessTexture; // map_Pr
    uint emissiveTexture;  // map_Ke
    uint flags;            // bit0: baseColor作为贴图乘色tint（模型setColor覆盖）；显式补齐到128字节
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

// 参与介质体积（均匀、轴对齐盒）：用于丁达尔效应/光柱的体积散射。
// boundsMin.xyz/boundsMax.xyz为世界空间AABB；boundsMin.w=消光系数sigma_t(1/m)；
// albedo.rgb=散射反照率(颜色)，albedo.w=各向异性g（保留，当前等向散射）。
struct GpuVolume {
    float4 boundsMin;
    float4 boundsMax;
    float4 albedo;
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
    int uVolumeCount;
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
    uint uReprojectAccum; // 1=仅动画/刚体几何变化且相机静止：用逐像素运动向量重投影上一帧累积历史
};

[[vk::binding(0, 0)]] StructuredBuffer<float4> gTLASNodes;
[[vk::binding(1, 0)]] StructuredBuffer<uint4> gInstances;
[[vk::binding(2, 0)]] StructuredBuffer<float4> gBLASNodes;
[[vk::binding(3, 0)]] StructuredBuffer<float4> gTris;
[[vk::binding(4, 0)]] StructuredBuffer<float2> gUVs;
[[vk::binding(5, 0)]] StructuredBuffer<GpuMaterial> gMaterials;
[[vk::binding(6, 0)]] StructuredBuffer<GpuLight> gLights;
[[vk::binding(27, 0)]] StructuredBuffer<GpuVolume> gVolumes;
[[vk::binding(28, 0)]] StructuredBuffer<float4> gTangents;
[[vk::binding(29, 0)]] StructuredBuffer<float4> gPrevPos; // 三角形角点上一帧世界坐标（逐顶点运动向量）
[[vk::binding(14, 0)]] StructuredBuffer<float4> gNormals;

[[vk::binding(7, 0)]] Sampler2DArray<float4> uTextures;
[[vk::binding(8, 0), vk::image_format("rgba32f")]] RWTexture2D<float4> gAccum;
// 动画/刚体连续帧渐进累积历史（双缓冲）：30=上一帧累积颜色，31=上一帧元数据(主命中viewZ/天空哨兵)，
// 32=当前帧元数据写入（R32F）。重投影时按逐像素运动向量回采上一帧历史并做深度一致性校验。
[[vk::binding(30, 0)]] Sampler2D<float4> gAccumPrev;
[[vk::binding(31, 0)]] Sampler2D<float> gAccumMetaPrev;
[[vk::binding(32, 0), vk::image_format("r32f")]] RWTexture2D<float> gAccumMeta;
// NRD专用世界空间运动向量（XYZ=上一帧世界坐标-当前世界坐标，静态几何为0；相机运动由NRD内部处理）
[[vk::binding(33, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> gGbufNrdMotion;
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
#define uVolumeCount         U.uVolumeCount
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
#define uReprojectAccum      U.uReprojectAccum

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
    float3 tangent; // 插值世界空间切线（法线贴图TBN）
    float3 prevPos; // 插值上一帧世界坐标（蒙皮/morph/刚体统一的逐顶点运动向量）
    uint instance; // TLAS实例下标（gInstances / gInstanceMotion的下标），动态物体运动向量用
};

// 材质不透明度：opacity因子 × map_Kd的alpha × map_d遮罩(R通道，灰度图定义黑透明白不透明)
float MaterialAlpha(uint material, float2 uv) {
    if (int(material) >= uMaterialCount) return 1.0;
    const GpuMaterial m = gMaterials[material];
    float alpha = clamp(m.opacity, 0.0, 1.0);
    if (m.diffuseTexture != 0u) alpha *= uTextures.SampleLevel(float3(uv, float(m.diffuseTexture)), 0).a;
    if (m.opacityTexture != 0u) alpha *= uTextures.SampleLevel(float3(uv, float(m.opacityTexture)), 0).r;
    return clamp(alpha, 0.0, 1.0);
}

#if !HW_RT
bool TraceScene(float3 ro, float3 rd, float tMax, bool anyHit, bool alphaTest, out HitInfo hit) {
    hit.t = tMax;
    hit.normal = float3(0.0, 0.0, 0.0);
    hit.geoNormal = float3(0.0, 0.0, 0.0);
    hit.material = 0u;
    hit.uv = float2(0.0, 0.0);
    hit.tangent = float3(0.0, 0.0, 0.0);
    hit.prevPos = float3(0.0, 0.0, 0.0);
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
                            const float3 interpT = gTangents[base].xyz * baryW
                                                 + gTangents[base + 1u].xyz * baryU
                                                 + gTangents[base + 2u].xyz * baryV;
                            hit.material = mi;
                            hit.uv = uv;
                            hit.tangent = interpT;
                            hit.prevPos = gPrevPos[base].xyz * baryW
                                        + gPrevPos[base + 1u].xyz * baryU
                                        + gPrevPos[base + 2u].xyz * baryV;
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
    hit.tangent = float3(0.0, 0.0, 0.0);
    hit.prevPos = float3(0.0, 0.0, 0.0);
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
        hit.tangent = gTangents[base].xyz * baryW
                    + gTangents[base + 1u].xyz * bary.x
                    + gTangents[base + 2u].xyz * bary.y;
        hit.prevPos = gPrevPos[base].xyz * baryW
                    + gPrevPos[base + 1u].xyz * bary.x
                    + gPrevPos[base + 2u].xyz * bary.y;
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

static const float3 GBUF_LUM = float3(0.2126, 0.7152, 0.0722);
static const float GBUF_MIN_ROUGHNESS = 1.5 / 512.0;
static const uint kNormalHeightFlag = 0x80000000u;
static const uint kNormalHeightAlphaFlag = 0x40000000u;
static const uint kNormalLayerMask = 0x3fffffffu;

float3 SampleMapLayer(uint layer, float2 uv) {
    if (layer == 0u) return float3(1.0, 1.0, 1.0);
    return uTextures.SampleLevel(float3(uv, float(layer & kNormalLayerMask)), 0).rgb;
}

float3 MaterialAlbedo(GpuMaterial mat, float2 uv) {
    if (mat.diffuseTexture != 0u) {
        float3 tex = max(uTextures.SampleLevel(float3(uv, float(mat.diffuseTexture)), 0).rgb, float3(0.0, 0.0, 0.0));
        if ((mat.flags & 1u) != 0u) tex *= max(mat.baseColor, float3(0.0, 0.0, 0.0));
        return tex;
    }
    return max(mat.baseColor, float3(0.0, 0.0, 0.0));
}

// 与光栅端一致的金属度混合（无贴图调制版本）
float3 MaterialSpecular(GpuMaterial mat, float3 albedo) {
    return lerp(max(mat.specular, float3(0.0, 0.0, 0.0)), max(albedo, float3(0.0, 0.0, 0.0)),
                clamp(mat.metallic, 0.0, 1.0));
}

// 贴图映射调制后的镜面F0：map_Ks（镜面颜色/强度遮罩）× map_refl（反射遮罩）
float3 MaterialSpecularAt(GpuMaterial mat, float3 albedo, float2 uv) {
    float3 f0 = MaterialSpecular(mat, albedo);
    if (mat.specularTexture != 0u) f0 *= max(SampleMapLayer(mat.specularTexture, uv), float3(0.0, 0.0, 0.0));
    if (mat.reflectionTexture != 0u) f0 *= max(SampleMapLayer(mat.reflectionTexture, uv), float3(0.0, 0.0, 0.0));
    return max(f0, float3(0.0, 0.0, 0.0));
}

float MaterialShininess(GpuMaterial mat) {
    const float r = clamp(mat.roughness, 0.04, 1.0);
    return clamp(2.0 / (r * r) - 2.0, 1.0, 2048.0);
}

float ShininessFromRoughness(float rough) {
    const float r = clamp(rough, 0.04, 1.0);
    return clamp(2.0 / (r * r) - 2.0, 1.0, 2048.0);
}

float MaterialTransmissionMax(GpuMaterial mat) {
    return clamp(max(mat.transmission.r, max(mat.transmission.g, mat.transmission.b)), 0.0, 1.0);
}

float MaterialRoughness(GpuMaterial mat) {
    return clamp(mat.roughness, GBUF_MIN_ROUGHNESS, 1.0);
}

// map_Pr粗糙度贴图（取R通道）乘基础粗糙度
float MaterialRoughnessAt(GpuMaterial mat, float2 uv) {
    float r = clamp(mat.roughness, 0.04, 1.0);
    if (mat.roughnessTexture != 0u) {
        r *= clamp(uTextures.SampleLevel(float3(uv, float(mat.roughnessTexture)), 0).r, 0.02, 1.0);
    }
    return clamp(r, GBUF_MIN_ROUGHNESS, 1.0);
}

// map_Ke自发光贴图乘emission因子
float3 MaterialEmissionAt(GpuMaterial mat, float2 uv) {
    float3 e = max(mat.emission, float3(0.0, 0.0, 0.0));
    if (mat.emissiveTexture != 0u) e *= max(SampleMapLayer(mat.emissiveTexture, uv), float3(0.0, 0.0, 0.0));
    return e;
}

// map_Ka环境光/遮蔽贴图（取R通道）：作为漫反射albde的AO近似
float MaterialAOAt(GpuMaterial mat, float2 uv) {
    if (mat.ambientTexture == 0u) return 1.0;
    return clamp(uTextures.SampleLevel(float3(uv, float(mat.ambientTexture)), 0).r, 0.0, 1.0);
}

// map_Bump：切线空间法线图（RGB→[-1,1]）或灰度高程图（邻域高度差构造法线）；TBN由命中点插值切线构造
float3 MaterialNormalAt(GpuMaterial mat, float3 N, float3 tangent, float2 uv) {
    if (mat.normalTexture == 0u) return N;
    N = normalize(N);
    float3 T = tangent - N * dot(tangent, N);
    if (dot(T, T) < 1e-10) {
        const float3 up = abs(N.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        T = cross(up, N);
    }
    T = normalize(T);
    const float3 B = normalize(cross(N, T));
    float3 n;
    if ((mat.normalTexture & kNormalHeightFlag) != 0u) {
        const float eps = 1.0 / 256.0;
        const float hC = SampleMapLayer(mat.normalTexture, uv).r;
        const float hU = SampleMapLayer(mat.normalTexture, uv + float2(eps, 0.0)).r;
        const float hV = SampleMapLayer(mat.normalTexture, uv + float2(0.0, eps)).r;
        n = normalize(float3((hC - hU) * 9.0, (hC - hV) * 9.0, 1.0));
    } else {
        n = SampleMapLayer(mat.normalTexture, uv) * 2.0 - 1.0;
        n.z = max(n.z, 0.05);
        n = normalize(n);
    }
    return normalize(T * n.x + B * n.y + N * n.z);
}

// 视差遮挡映射(POM)：当map_Bump携带高度（纯灰度高程图，或法线图alpha通道高程）时，
// 沿切线空间视角方向在高度场内步进，返回视线实际命中的表面UV；无高度/视线接近法线方向时直接返回原UV。
float2 ParallaxUV(GpuMaterial mat, float3 N, float3 tangent, float2 uv, float3 V) {
    const uint nf = mat.normalTexture;
    const bool heightOnly = (nf & kNormalHeightFlag) != 0u;
    const bool heightAlpha = (nf & kNormalHeightAlphaFlag) != 0u;
    if (!heightOnly && !heightAlpha) return uv;
    N = normalize(N);
    float3 T = tangent - N * dot(tangent, N);
    if (dot(T, T) < 1e-10) {
        const float3 up = abs(N.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        T = cross(up, N);
    }
    T = normalize(T);
    const float3 B = normalize(cross(N, T));
    float3 vt = float3(dot(V, T), dot(V, B), dot(V, N));
    if (vt.z < 0.0) vt = -vt;
    if (length(vt.xy) < 0.025) return uv;
    // 高度图以1.0为表面基准、数值越小越凹；0.010UV对应约5cm的视差幅度（当前博物馆UV尺度）
    const float kHeightScale = 0.010;
    const float2 shift = clamp(vt.xy / max(vt.z, 0.25), float2(-3.0, -3.0), float2(3.0, 3.0)) * kHeightScale;
    if (length(shift) < 0.0002) return uv;
    const uint layer = nf & kNormalLayerMask;
    const float numLayers = lerp(20.0, 8.0, saturate(vt.z));
    const float layerDepth = 1.0 / numLayers;
    const float2 delta = shift / numLayers;
    float2 curUV = uv;
    float curLayer = 0.0;
    float depth = 1.0 - (heightOnly ? uTextures.SampleLevel(float3(curUV, float(layer)), 0).r
                                     : uTextures.SampleLevel(float3(curUV, float(layer)), 0).a);
    float2 prevUV = curUV;
    float prevDepth = depth;
    [loop] for (int i = 0; i < 24; ++i) {
        if (curLayer >= depth - 0.0004) break;
        prevUV = curUV;
        prevDepth = depth;
        curUV -= delta;
        curLayer += layerDepth;
        depth = 1.0 - (heightOnly ? uTextures.SampleLevel(float3(curUV, float(layer)), 0).r
                                  : uTextures.SampleLevel(float3(curUV, float(layer)), 0).a);
    }
    // 前后两层线性插值，减轻层间台阶
    const float afterDepth = depth - curLayer;
    const float beforeDepth = prevDepth - (curLayer - layerDepth);
    const float w = saturate(afterDepth / max(afterDepth - beforeDepth, 1e-5));
    return lerp(prevUV, curUV, w);
}

struct SurfData {
    float3 albedo;
    float3 specular;     // 已乘map_Ks/map_refl的F0
    float3 emission;
    float3 transTint;
    float transparency;
    float roughness;
    float ao;
    float metallic;
    float transAmt;
    float ior;
    float sheenW;
    float sheenRough;
    float cc;
    float ccR;
    float aniso;
    float fur;
    float3 sheenCol;
};

SurfData MakeSurfData(GpuMaterial mat, float3 N, float3 tangent, float2 uv) {
    SurfData s;
    s.albedo = MaterialAlbedo(mat, uv);
    s.specular = MaterialSpecularAt(mat, s.albedo, uv);
    s.emission = MaterialEmissionAt(mat, uv);
    s.transAmt = MaterialTransmissionMax(mat);
    s.transTint = max(s.albedo, float3(0.02, 0.02, 0.02)) * clamp(mat.transmission, float3(0.02, 0.02, 0.02), float3(1.0, 1.0, 1.0));
    s.roughness = MaterialRoughnessAt(mat, uv);
    s.ao = MaterialAOAt(mat, uv);
    s.metallic = clamp(mat.metallic, 0.0, 1.0);
    s.ior = clamp(mat.ior, 1.0, 2.5);
    s.sheenW = clamp(clamp(mat.sheen, 0.0, 1.0) + clamp(mat.fur, 0.0, 1.0) * 0.8, 0.0, 1.5);
    s.sheenRough = clamp(mat.sheenRoughness, 0.05, 1.0);
    s.cc = clamp(mat.clearcoat, 0.0, 1.0);
    s.ccR = clamp(mat.clearcoatRoughness, 0.01, 1.0);
    s.aniso = clamp(mat.anisotropy, 0.0, 1.0);
    s.fur = clamp(mat.fur, 0.0, 1.0);
    s.sheenCol = lerp(float3(1.0, 1.0, 1.0), max(s.albedo, float3(0.0, 0.0, 0.0)), 0.5);
    return s;
}

// 清漆/绒面/毛绒对直接光高光的近似合成项（供NEE使用；与间接采样lobe保持一致）
float3 MaterialDirectSpec(SurfData s, float3 V, float3 N) {
    const float NoV = saturate(dot(N, V));
    const float grazing = pow(1.0 - NoV, 5.0);
    const float3 coat = float3(0.04 + 0.96 * grazing) * s.cc;
    const float3 sheen = s.sheenCol * s.sheenW * (0.15 + 0.85 * pow(1.0 - NoV, 2.5));
    return s.specular * lerp(1.0, 1.6, s.aniso) + coat + sheen;
}


static const float GBUF_MISS_VIEWZ_SCALE = 2.0;

uint MaterialID(GpuMaterial mat) {
    const float lumD = dot(max(mat.baseColor, float3(0.0, 0.0, 0.0)), GBUF_LUM);
    const float lumS = dot(max(mat.specular, float3(0.0, 0.0, 0.0)), GBUF_LUM);
    const float lumE = dot(max(mat.emission, float3(0.0, 0.0, 0.0)), GBUF_LUM);
    if (lumE > 0.05 && lumE > 2.0 * max(lumD, lumS)) return 3u;
    // 透射材质（玻璃/亚克力）单独归为ID 2：NRD合成端对该类像素直接输出渐进累积结果
    if (MaterialTransmissionMax(mat) > 0.02) return 2u;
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
    float3 prevPosition; // 上一帧世界坐标（逐顶点/逐角点插值；蒙皮/morph/刚体统一）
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

    // 动态物体运动向量：优先使用几何快照提供的逐顶点上一帧世界坐标（蒙皮/morph/刚体统一）；
    // 若该角点数据缺失（全零）则退回实例prevFromCur刚体矩阵变换。
    float3 prevWorldPos = worldPos;
    if (p.hit) {
        prevWorldPos = p.prevPosition;
        const bool validPrev = dot(prevWorldPos, prevWorldPos) > 1e-12 || dot(worldPos, worldPos) <= 1e-12;
        if (!validPrev) {
            const uint base = p.instance * 4u;
            const float4 c0 = gInstanceMotion[base + 0u];
            const float4 c1 = gInstanceMotion[base + 1u];
            const float4 c2 = gInstanceMotion[base + 2u];
            const float4 c3 = gInstanceMotion[base + 3u];
            prevWorldPos = c0.xyz * worldPos.x + c1.xyz * worldPos.y + c2.xyz * worldPos.z + c3.xyz;
        }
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
    // NRD 2.5D运动向量约定：mv.z = viewZPrev - viewZ（NRD: viewZprev = viewZ + MV.z）；
    // 符号写反会让动画/移动物体的上一帧深度失配，NRD判定为遮挡而丢弃历史 -> 1spp空间降噪噪点。
    const float mvZ = p.hit ? (viewZPrev - viewZ) : 0.0;

    const float storedViewZ = p.hit ? viewZ
                                    : -GBUF_MISS_VIEWZ_SCALE * max(uDenoisingRange, 1.0);

    gGbufNormalRoughness[pixel] = PackNormalRoughness(p.normal, p.roughness, p.materialID);
    gGbufViewZ[pixel] = storedViewZ;
    gGbufMotion[pixel] = float4(mvPix, mvZ, 0.0);
    // NRD世界空间运动向量：仅物体/顶点自身位移；静态几何为0，相机运动由NRD用相机矩阵自行重投影。
    // 屏幕空间MV受相机运动+抖动+斜视角深度梯度影响，移动视角时易使NRD历史被误判为遮挡而整屏噪点。
    const float3 worldMotion = p.hit ? (prevWorldPos - worldPos) : float3(0.0, 0.0, 0.0);
    gGbufNrdMotion[pixel] = float4(worldMotion, 0.0);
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

// 按“预估贡献”加权的光源选择：多灯场景（尤其点光/聚光混合）不再等概率命中弱灯，
// 显著降低NEE方差；选中后按实际选择概率selectionPdf做重要性补偿。
float LightSelectionWeight(const GpuLight L) {
    const float lum = dot(max(L.colorIntensity.rgb, float3(0.0, 0.0, 0.0)), GBUF_LUM);
    if (lum <= 1e-10) return 0.0;
    const int type = int(L.positionType.w);
    if (type == 3) {
        // 面光：总功率随面积增长（限幅避免超大面光独占采样预算）
        const float area = 4.0 * max(L.areaRight.w, 0.0) * max(L.areaUp.w, 0.0);
        return lum * clamp(area, 0.05, 2.0);
    }
    // 聚光/点光/方向光：直接按辐射亮度加权（窄锥聚光对其锥内点仍然是主贡献，不能再按锥角折减，
    // 否则如丁达尔暗室这类仅由窄聚光照明的体积样本几乎选不中聚光，方差极大）
    return lum;
}

int PickLight(inout uint rng, out float selectionPdf) {
    selectionPdf = 1.0;
    if (uLightCount <= 0) return -1;
    float total = 0.0;
    for (int i = 0; i < uLightCount; ++i) {
        total += LightSelectionWeight(gLights[i]);
    }
    if (total <= 1e-10) return -1;
    const float r = Rand(rng) * total;
    float acc = 0.0;
    int chosen = -1;
    float chosenW = 0.0;
    for (int i = 0; i < uLightCount; ++i) {
        const float w = LightSelectionWeight(gLights[i]);
        acc += w;
        if (r <= acc) {
            if (w > 0.0) { chosen = i; chosenW = w; }
            break;
        }
    }
    if (chosen < 0) {
        for (int i = uLightCount - 1; i >= 0; --i) {
            const float w = LightSelectionWeight(gLights[i]);
            if (w > 0.0) { chosen = i; chosenW = w; break; }
        }
    }
    if (chosen < 0) return -1;
    selectionPdf = max(chosenW / total, 1e-8);
    return chosen;
}

float3 SampleDirectLight(float3 hitPos, float3 N, float3 Ng, float3 V, float3 R, float nExp,
                         float3 albedo, float3 specular, int lobeMode, inout uint rng) {
    if (uEnableDirectLighting == 0 || uLightCount <= 0) return float3(0.0, 0.0, 0.0);

    float selectionPdf = 1.0;
    const int idx = PickLight(rng, selectionPdf);
    if (idx < 0) return float3(0.0, 0.0, 0.0);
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
    const float totalPdf = max(lightPdf * selectionPdf, 1e-8);
    return (f * Le) * (ndl / totalPdf);
}

// ---------------- 参与介质（均匀AABB体积）：透射率+单次散射入射 ----------------
// 介质透射率：把射线[0,tMax]穿过各体积的消光按exp(-sigma_t * 重叠长度) 相乘（体积互不重叠时为精确解）。
float3 MediaTransmittance(float3 ro, float3 rd, float tMax) {
    float tr = 1.0;
    if (uVolumeCount <= 0 || tMax <= 0.0) return float3(1.0, 1.0, 1.0);
    const float3 invDir = SafeInvDir(rd);
    for (int vi = 0; vi < uVolumeCount; ++vi) {
        const GpuVolume V = gVolumes[vi];
        const float3 t0 = (V.boundsMin.xyz - ro) * invDir;
        const float3 t1 = (V.boundsMax.xyz - ro) * invDir;
        const float3 tsm = min(t0, t1);
        const float3 tbg = max(t0, t1);
        const float tn = max(max(tsm.x, tsm.y), max(tsm.z, 0.0));
        const float tf = min(min(tbg.x, tbg.y), min(tbg.z, tMax));
        if (tf <= tn) continue;
        const float sigmaT = max(V.boundsMin.w, 0.0);
        if (sigmaT > 1e-8) tr *= exp(-sigmaT * (tf - tn));
    }
    return float3(tr, tr, tr);
}

// 体积内一点p沿wi方向到达某光源的入射光（含阴影可见性、光源选择概率与介质沿阴影射线的透射衰减）。
float3 VolumeDirectLight(float3 p, inout uint rng) {
    if (uEnableDirectLighting == 0 || uLightCount <= 0) return float3(0.0, 0.0, 0.0);
    float selectionPdf = 1.0;
    const int idx = PickLight(rng, selectionPdf);
    if (idx < 0) return float3(0.0, 0.0, 0.0);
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
        const float3 toLight = L.positionType.xyz - p;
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
            const float3 q = L.positionType.xyz + right * (ruv.x * hw) + up * (ruv.y * hh);
            const float3 toLight = q - p;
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

    const float3 shadowOrigin = p + wi * (SURFACE_BIAS * 2.0);
    const float shadowMax = lightDist - max(SURFACE_BIAS * 4.0, lightDist * 1e-4);
    if (shadowMax <= 1e-4 || OccludedScene(shadowOrigin, wi, shadowMax)) return float3(0.0, 0.0, 0.0);
    // 沿阴影射线的介质消光（光源位于雾中时产生柔和衰减）
    const float3 shadowT = MediaTransmittance(shadowOrigin, wi, shadowMax);
    return (Le * shadowT) / max(lightPdf * selectionPdf, 1e-8);
}

// 沿射线[0,tMax]在体积内的单次散射积分（等向相位1/4π）：
// 段内均匀取一个散射点x，贡献 ≈ sigma_s * 段长 * avg(T(0→x) * T(x→光源)) * Le * 1/(4π)。
// 多体积相互重叠时按独立相加近似（本演示场景各体积互不重叠）。
float3 VolumeInscatter(float3 ro, float3 rd, float tMax, inout uint rng) {
    float3 result = float3(0.0, 0.0, 0.0);
    if (uVolumeCount <= 0 || tMax <= 0.0) return result;
    const float3 invDir = SafeInvDir(rd);
    for (int vi = 0; vi < uVolumeCount; ++vi) {
        const GpuVolume V = gVolumes[vi];
        const float3 t0 = (V.boundsMin.xyz - ro) * invDir;
        const float3 t1 = (V.boundsMax.xyz - ro) * invDir;
        const float3 tsm = min(t0, t1);
        const float3 tbg = max(t0, t1);
        const float tn = max(max(tsm.x, tsm.y), max(tsm.z, 0.0));
        const float tf = min(min(tbg.x, tbg.y), min(tbg.z, tMax));
        if (tf <= tn) continue;
        const float sigmaT = max(V.boundsMin.w, 0.0);
        if (sigmaT <= 1e-8) continue;
        const float3 albedo = clamp(V.albedo.rgb, float3(0.0, 0.0, 0.0), float3(1.0, 1.0, 1.0));
        const float3 sigmaS = float3(sigmaT * albedo.r, sigmaT * albedo.g, sigmaT * albedo.b);
        if (sigmaS.r + sigmaS.g + sigmaS.b <= 1e-10) continue;

        const float segLen = tf - tn;
        // 段内3层分层取样（等距分层+层内抖动）估计单散射积分，降低掠过光柱长段的萤火虫方差
        const int kVolSamples = 3;
        float3 leSum = float3(0.0, 0.0, 0.0);
        for (int si = 0; si < kVolSamples; ++si) {
            const float u = (float(si) + Rand(rng)) / float(kVolSamples);
            const float ts = lerp(tn, tf, clamp(u, 0.0, 1.0));
            const float3 p = ro + rd * ts;
            leSum += VolumeDirectLight(p, rng);
        }
        const float3 leVis = leSum / float(kVolSamples);
        // 段内取样点处的平均到达透射率avg_{x∈[0,L]}(exp(-sigma_t x)) = (1-exp(-sigma_t L))/(sigma_t L)
        const float trAvg = (1.0 - exp(-sigmaT * segLen)) / max(sigmaT * segLen, 1e-6);
        const float phase = 1.0 / (4.0 * PI);
        result += sigmaS * (segLen * trAvg * phase) * leVis;
    }
    // 限制单样本体积入射的极端尖峰（萤火虫），其余通道由累积与降噪平滑
    return min(result, float3(RADIANCE_CLAMP, RADIANCE_CLAMP, RADIANCE_CLAMP));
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
    float3 volume;        // 参与介质体积散射入射（不按albedo解调，走NRD镜面通道）
    bool  transmissive;   // 主命中是否为透射材质（玻璃/亚克力：NRD合成端绕过降噪直接取累积结果）
};

// ---------------- 高级材质BSDF辅助（漫反射+基础镜面+清漆+绒面/毛绒+透射折射） ----------------
float Pow5(float x) {
    const float x2 = x * x;
    return x2 * x2 * x;
}

float3 CosineSample(float3 n, inout uint rng) {
    const float u1 = Rand(rng);
    const float u2 = Rand(rng);
    const float r = sqrt(u1);
    const float phi = TWO_PI * u2;
    float3 t, b;
    BuildONB(n, t, b);
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(0.0, 1.0 - u1)));
}

// 在法线周围做粗糙扰动（清漆/磨砂玻璃反射方向）
float3 RoughNormal(float3 n, float roughness, inout uint rng) {
    const float a = clamp(roughness, 0.005, 1.0);
    const float cone = a * a * 0.85 + 0.015;
    const float u1 = Rand(rng);
    const float u2 = Rand(rng);
    const float r = sqrt(u1) * cone;
    const float phi = TWO_PI * u2;
    float3 t, b;
    BuildONB(n, t, b);
    return normalize(n + t * (r * cos(phi)) + b * (r * sin(phi)));
}

// 沿反射方向R采样Blinn幂律高光瓣（各向异性时按强度进一步收窄，等效拉长高光）
float3 SampleBlinnLobe(float3 R, float nExp, float aniso, inout uint rng) {
    const float ne = max(nExp * (1.0 + clamp(aniso, 0.0, 1.0) * 2.5), 1.0);
    const float u1 = Rand(rng);
    const float u2 = Rand(rng);
    const float cosA = pow(u1, 1.0 / (ne + 1.0));
    const float sinA = sqrt(max(0.0, 1.0 - cosA * cosA));
    const float phi = TWO_PI * u2;
    float3 t, b;
    BuildONB(R, t, b);
    return normalize(t * (sinA * cos(phi)) + b * (sinA * sin(phi)) + R * cosA);
}

float3 RefractDir(float3 I, float3 N, float eta) {
    const float cosI = -dot(N, I);
    const float k = 1.0 - eta * eta * (1.0 - cosI * cosI);
    if (k < 0.0) return float3(0.0, 0.0, 0.0);
    return normalize(eta * I + (eta * cosI - sqrt(k)) * N);
}

struct BSDFSample {
    float3 wi;
    float3 f;      // 乘cos/pdf后的路径吞吐权重
    bool isDiffuse;
};

// 对不透明表面按lobe权重采样：mode 0=全部(漫反射/基础镜面/清漆/绒面毛绒)，1=仅漫反射，2=仅镜面组合。
// 每个lobe各自按其pdf生成方向并乘以f*cos/pdf，避免手工混合pdf不一致导致的能量偏差。
BSDFSample SampleOpaqueBSDF(SurfData s, float3 N, float3 V, float3 R,
                            float nExp, int mode, inout uint rng) {
    BSDFSample bs;
    bs.wi = N;
    bs.f = float3(0.0, 0.0, 0.0);
    bs.isDiffuse = true;

    const float3 albedoD = max(s.albedo, float3(0.0, 0.0, 0.0)) * s.ao * (1.0 - s.metallic) * (1.0 - s.transAmt);
    const float3 F0 = s.specular;
    const float cc = s.cc;
    const float fur = s.fur;
    const float sheenW = s.sheenW;
    const float3 sheenCol = s.sheenCol;
    const float NoV = saturate(dot(N, V));
    const float graze = pow(1.0 - NoV, 3.0);

    const float wD = dot(albedoD, GBUF_LUM);
    const float wBase = dot(F0, GBUF_LUM);
    const float wCoat = cc * 0.35;
    const float wSheen = sheenW * dot(sheenCol, GBUF_LUM) * 0.22;
    const float wSpec = wBase + wCoat + wSheen;
    const float wTot = max(wD + wSpec, 1e-6);

    int lobe = 0; // 0 diffuse 1 base specular 2 clearcoat 3 sheen/fur
    if (mode == 1) {
        lobe = 0;
    } else if (mode == 2) {
        if (wSpec <= 1e-5) lobe = 1;
        else {
            const float r = Rand(rng) * wSpec;
            if (r < wBase) lobe = 1;
            else if (r < wBase + wCoat) lobe = 2;
            else lobe = 3;
        }
    } else {
        const float r = Rand(rng) * wTot;
        if (r < wD) lobe = 0;
        else {
            const float rs = r - wD;
            if (rs < wBase) lobe = 1;
            else if (rs < wBase + wCoat) lobe = 2;
            else lobe = 3;
        }
    }

    if (lobe == 0) {
        bs.wi = CosineSample(N, rng);
        bs.f = albedoD;
        bs.isDiffuse = true;
        return bs;
    }
    bs.isDiffuse = false;
    if (lobe == 1) {
        bs.wi = SampleBlinnLobe(R, nExp, s.aniso, rng);
        const float cosT = dot(N, bs.wi);
        if (cosT <= 1e-5) { bs.f = float3(0.0, 0.0, 0.0); return bs; }
        bs.f = F0 * cosT * lerp(1.0, 1.45, s.aniso);
        return bs;
    }
    if (lobe == 2) {
        const float3 nC = RoughNormal(N, s.ccR, rng);
        bs.wi = reflect(-V, nC);
        if (dot(N, bs.wi) <= 1e-5) { bs.f = float3(0.0, 0.0, 0.0); return bs; }
        const float Fc = 0.04 + 0.96 * Pow5(1.0 - saturate(dot(V, bs.wi)));
        const float c = cc * Fc * lerp(1.0, 2.2, cc);
        bs.f = float3(c, c, c);
        return bs;
    }
    bs.wi = CosineSample(N, rng);
    const float sr = s.sheenRough;
    const float NoL = saturate(dot(N, bs.wi));
    const float lobePow = lerp(2.8, 0.6, sr);
    bs.f = sheenCol * (sheenW * (0.25 + 1.35 * graze) * pow(NoL, lobePow) * lerp(0.75, 1.35, sr));
    return bs;
}

struct GlassSample {
    float3 wi;
    float3 f;
    float3 originOffset;
    bool reflected;
};

// 玻璃/透射材质：电介质菲涅尔事件选择（反射或折射）、粗糙度扰动向、穿入时按透射色染色。
// rawN为几何外法线（按三角形绕序），rd为入射方向；Ng为按入射方向摆正后的法线。
GlassSample SampleGlass(SurfData s, float3 rawN, float3 Ng, float3 rd, inout uint rng) {
    GlassSample g;
    g.wi = Ng;
    g.f = float3(0.0, 0.0, 0.0);
    g.originOffset = Ng * SURFACE_BIAS;
    const float ior = clamp(s.ior, 1.0, 2.5);
    const bool entering = dot(rawN, rd) < 0.0;
    const float3 Nf = Ng;
    const float rough = clamp(s.roughness, 0.0, 1.0);
    const float3 nPert = (rough > 0.02 && entering) ? RoughNormal(Nf, rough, rng) : Nf;

    // 电介质F0×(map_Ks×map_refl反射遮罩)
    const float f0Base = pow((ior - 1.0) / (ior + 1.0), 2.0);
    const float mask = clamp(max(s.specular.r, max(s.specular.g, s.specular.b)), 0.0, 2.0);
    const float f0 = clamp(f0Base * mask, 0.0, 0.98);
    const float cosI = saturate(dot(-rd, nPert));
    const float F = clamp(f0 + (1.0 - f0) * Pow5(1.0 - cosI), 0.0, 1.0);
    const float q = clamp(F, 0.05, 0.95);

    if (Rand(rng) < q) {
        g.wi = reflect(rd, nPert);
        if (dot(g.wi, Ng) < 0.0) g.wi = reflect(rd, Ng);
        g.f = float3(F / q, F / q, F / q) * float3(mask, mask, mask);
        g.originOffset = Ng * SURFACE_BIAS;
        g.reflected = true;
        return g;
    }
    const float eta = entering ? (1.0 / ior) : ior;
    float3 refr = RefractDir(rd, nPert, eta);
    if (dot(refr, refr) < 1e-6) {
        g.wi = reflect(rd, Ng);
        g.f = float3(1.0 / (1.0 - q), 1.0 / (1.0 - q), 1.0 / (1.0 - q));
        g.originOffset = Ng * SURFACE_BIAS;
        g.reflected = true;
        return g;
    }
    g.wi = refr;
    g.f = ((1.0 - F) / (1.0 - q)) * (entering ? s.transTint : float3(1.0, 1.0, 1.0));
    g.originOffset = -Ng * SURFACE_BIAS;
    g.reflected = false;
    return g;
}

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
    res.volume = float3(0.0, 0.0, 0.0);
    res.transmissive = false;

    primary.hit = false;
    primary.t = uTMax;
    primary.position = ro + rd * uTMax;
    primary.prevPosition = primary.position;
    primary.normal = float3(0.0, 0.0, 1.0);
    primary.albedo = float3(0.0, 0.0, 0.0);
    primary.roughness = 1.0;
    primary.materialID = 0u;
    primary.instance = 0u;
    primary.specular = float3(0.0, 0.0, 0.0);

    HitInfo hit0;
    if (!IntersectScene(ro, rd, uTMax, hit0)) {
        // 天空方向：环境辐射经主段介质透射衰减，叠加主段体积单次散射
        const float3 tMiss = MediaTransmittance(ro, rd, uTMax);
        const float3 vMiss = VolumeInscatter(ro, rd, uTMax, rng);
        res.sky = true;
        res.emission = max(EnvironmentRadiance(rd) * tMiss + vMiss, float3(0.0, 0.0, 0.0));
        return res;
    }

    // 主射线段（相机→首命中）的介质透射与体积散射：
    // 表面辐射整体乘Tprimary衰减；体积散射独立累加到res.volume（volRadiance）。
    const float3 Tprimary = MediaTransmittance(ro, rd, hit0.t);
    float3 volRadiance = VolumeInscatter(ro, rd, hit0.t, rng);

    const float3 hitPos = ro + rd * hit0.t;
    if (uMaterialCount <= 0) { res.volume = volRadiance; return res; }
    const uint mi = (int(hit0.material) < uMaterialCount) ? hit0.material : 0u;
    const GpuMaterial mat = gMaterials[mi];

    float3 N, Ng;
    OrientHitNormals(hit0.normal, hit0.geoNormal, rd, N, Ng);
    // 视差遮挡映射（灰度高程图）+法线/凹凸贴图：先按视角偏移UV，再在偏移后的UV处采样其余贴图与法线
    const float2 uv0 = ParallaxUV(mat, N, hit0.tangent, hit0.uv, -rd);
    N = MaterialNormalAt(mat, N, hit0.tangent, uv0);
    const SurfData surf0 = MakeSurfData(mat, N, hit0.tangent, uv0);
    const float3 albedo = surf0.albedo;
    const float3 specular = surf0.specular;
    const float transAmt = surf0.transAmt;
    res.emission = surf0.emission;
    // 原始外法线（未按入射摆正）：玻璃穿透方向判定（进入/离开）
    float3 rawN = normalize(hit0.normal);
    if (dot(rawN, hit0.geoNormal) < 0.0) rawN = -rawN;

    if (firstSample) {
        primary.hit = true;
        primary.t = hit0.t;
        primary.position = hitPos;
        primary.prevPosition = hit0.prevPos;
        primary.normal = N;
        // 透射材质没有漫反射反照率：diffuse引导置零，能量全部归入镜面通道（map_Ka遮蔽也反映到引导反照率）
        primary.albedo = (transAmt > 0.02) ? albedo * (1.0 - transAmt) : albedo * surf0.ao * (1.0 - surf0.metallic);
        primary.roughness = surf0.roughness;
        primary.materialID = MaterialID(mat);
        primary.instance = hit0.instance;
        primary.specular = clamp(transAmt > 0.02 ? lerp(float3(0.04, 0.04, 0.04), specular, transAmt) : specular,
                                 float3(0.0, 0.0, 0.0), float3(1.0, 1.0, 1.0));
    }

    const int depthLimit = clamp(uMaxDepth, 1, 64);
    const float3 V = -rd;
    const float nExp = ShininessFromRoughness(surf0.roughness);
    const float3 R = reflect(-V, N);
    const float primaryViewZ = mul(uWorldToView, float4(hitPos, 1.0)).z;

    float3 radiance = float3(0.0, 0.0, 0.0);
    float3 wi = N;
    float3 throughput = float3(0.0, 0.0, 0.0);
    float selectProb = 1.0;
    float3 originOffset = Ng * SURFACE_BIAS;

    if (transAmt > 0.02) {
        // 玻璃/透射首命中：不参与NRD漫反射/镜面通道拆分，整体记为镜面传输
        res.lobeSelected = true;
        res.isDiffuse = false;
        // 仅清透材质（亚克力等低粗糙度透射）绕过NRD；磨砂玻璃仍是粗糙透射，交回NRD时域降噪
        res.transmissive = (surf0.roughness < 0.12);
        selectProb = 1.0;
        const GlassSample gs = SampleGlass(surf0, rawN, Ng, rd, rng);
        wi = gs.wi;
        throughput = gs.f;
        originOffset = gs.originOffset;
        res.rawSpecHitDist = 0.0;
        res.normHitDist = 1.0;
    } else {
        const float3 albedoD = max(albedo, float3(0.0, 0.0, 0.0)) * surf0.ao * (1.0 - clamp(mat.metallic, 0.0, 1.0));
        const float lumD = dot(albedoD, GBUF_LUM);
        const float3 directSpec = MaterialDirectSpec(surf0, V, N);
        const float lumS = dot(directSpec, GBUF_LUM);
        const float pDiffuse = (lumD + lumS <= 1e-8) ? 1.0
            : ((lumD / (lumD + lumS) < NRD_LOBE_TOLERANCE) ? 0.0
               : ((lumD / (lumD + lumS) > 1.0 - NRD_LOBE_TOLERANCE) ? 1.0
                  : clamp(lumD / (lumD + lumS), NRD_LOBE_MIN_PROB, NRD_LOBE_MAX_PROB)));

        float rnd;
        if (firstSample) rnd = frac(Bayer4x4(pixel) + Weyl1D(uFrameIndex));
        else rnd = Rand(rng);
        const bool isDiffuse = rnd < pDiffuse;
        selectProb = isDiffuse ? pDiffuse : (1.0 - pDiffuse);
        if (selectProb <= 1e-6) {
            // 表面瓣未被采样到：仍保留体积散射贡献（走镜面通道）
            res.lobeSelected = (volRadiance.r + volRadiance.g + volRadiance.b) > 0.0;
            res.isDiffuse = false;
            res.normHitDist = 1.0;
            res.rawSpecHitDist = 65504.0;
            res.volume = volRadiance;
            return res;
        }
        res.lobeSelected = true;
        res.isDiffuse = isDiffuse;

        // 显式直接光：仅累加到当前选中的lobe（与NRD分解保持一致）
        radiance += SampleDirectLight(hitPos, N, Ng, V, R, nExp,
                                      isDiffuse ? albedoD : float3(0.0, 0.0, 0.0),
                                      isDiffuse ? float3(0.0, 0.0, 0.0) : directSpec,
                                      isDiffuse ? 1 : 2, rng);

        if (depthLimit > 1) {
            const BSDFSample bs = SampleOpaqueBSDF(surf0, N, V, R, nExp, isDiffuse ? 1 : 2, rng);
            wi = bs.wi;
            throughput = bs.f;
            const float wx = max(throughput.r, max(throughput.g, throughput.b));
            if (!(wx > 1e-6) || AnyBad(throughput)) {
                const float3 chan0 = (radiance * Tprimary) / selectProb;
                res.normHitDist = 1.0;
                if (isDiffuse) res.diffuse = chan0; else res.specular = chan0;
                res.rawSpecHitDist = isDiffuse ? 0.0 : 65504.0;
                res.volume = volRadiance;
                return res;
            }
        }
    }

    if (depthLimit <= 1 || max(throughput.r, max(throughput.g, throughput.b)) <= 1e-6) {
        const float3 chan = (radiance * Tprimary) / selectProb;
        res.normHitDist = 1.0;
        if (res.isDiffuse) res.diffuse = chan; else res.specular = chan;
        res.volume = volRadiance;
        return res;
    }

    // 首段后的俄罗斯轮盘：保持吞吐期望不变
    if (uEnableRR != 0 && uRRStartDepth <= 0 && transAmt <= 0.02) {
        const float pSurvive = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.05, 0.95);
        if (Rand(rng) >= pSurvive) {
            const float3 chan = (radiance * Tprimary) / selectProb;
            res.normHitDist = 1.0;
            if (res.isDiffuse) res.diffuse = chan; else res.specular = chan;
            res.rawSpecHitDist = res.isDiffuse ? 0.0 : 65504.0;
            res.volume = volRadiance;
            return res;
        }
        throughput /= pSurvive;
    }

    float rawHitDist = NRD_BOUNCE_HITDIST_MISS;
    ro = hitPos + originOffset;
    rd = wi;

    for (int depth = 1; depth < depthLimit; ++depth) {
        HitInfo h2;
        if (!IntersectScene(ro, rd, uTMax, h2)) {
            // 逃逸段：体积散射+环境辐射（均按本段透射率衰减）
            const float3 tMiss = MediaTransmittance(ro, rd, uTMax);
            volRadiance += throughput * VolumeInscatter(ro, rd, uTMax, rng);
            radiance += throughput * tMiss * EnvironmentRadiance(rd);
            break;
        }
        // 本段（上一命中点/相机→当前命中点）的介质透射与体积散射
        const float3 tSeg = MediaTransmittance(ro, rd, h2.t);
        volRadiance += throughput * VolumeInscatter(ro, rd, h2.t, rng);
        throughput *= tSeg;
        if (max(throughput.r, max(throughput.g, throughput.b)) < 1e-6 || AnyBad(throughput)) break;
        if (depth == 1 && !res.isDiffuse) rawHitDist = h2.t;

        const float3 hp = ro + rd * h2.t;
        uint mi2 = h2.material;
        if (int(mi2) >= uMaterialCount) mi2 = 0u;
        const GpuMaterial matNext = gMaterials[mi2];
        float3 N2, Ng2;
        OrientHitNormals(h2.normal, h2.geoNormal, rd, N2, Ng2);
        const float3 V2 = -rd;
        const float2 uv2 = ParallaxUV(matNext, N2, h2.tangent, h2.uv, V2);
        const float3 emissionNext = MaterialEmissionAt(matNext, uv2);
        radiance += throughput * emissionNext;

        N2 = MaterialNormalAt(matNext, N2, h2.tangent, uv2);
        const SurfData surf2 = MakeSurfData(matNext, N2, h2.tangent, uv2);
        const float trans2 = surf2.transAmt;

        if (trans2 > 0.02) {
            // 后续命中玻璃：沿折射/反射继续传输，不产生NEE（透射焦散由路径采样自然形成）
            float3 rawN2 = normalize(h2.normal);
            if (dot(rawN2, h2.geoNormal) < 0.0) rawN2 = -rawN2;
            const GlassSample gs2 = SampleGlass(surf2, rawN2, Ng2, rd, rng);
            throughput *= gs2.f;
            if (max(throughput.r, max(throughput.g, throughput.b)) < 1e-5 || AnyBad(throughput)) break;
            ro = hp + gs2.originOffset;
            rd = gs2.wi;
            continue;
        }

        const float nExp2 = ShininessFromRoughness(surf2.roughness);
        const float3 R2 = reflect(-V2, N2);
        const float3 albedoD2 = max(surf2.albedo, float3(0.0, 0.0, 0.0)) * surf2.ao * (1.0 - clamp(matNext.metallic, 0.0, 1.0));
        const float3 directSpec2 = MaterialDirectSpec(surf2, V2, N2);

        radiance += throughput * SampleDirectLight(hp, N2, Ng2, V2, R2, nExp2, albedoD2, directSpec2, 0, rng);

        if (depth + 1 >= depthLimit) break;

        const BSDFSample bs2 = SampleOpaqueBSDF(surf2, N2, V2, R2, nExp2, 0, rng);
        throughput *= bs2.f;
        if (max(throughput.r, max(throughput.g, throughput.b)) < 1e-5 || AnyBad(throughput)) break;

        if (uEnableRR != 0 && depth >= uRRStartDepth) {
            const float pSurvive = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.05, 0.95);
            if (Rand(rng) >= pSurvive) break;
            throughput /= pSurvive;
        }

        ro = hp + Ng2 * SURFACE_BIAS;
        rd = bs2.wi;
    }

    const float3 channelRadiance = (radiance * Tprimary) / selectProb;
    const float roughnessForHit = res.isDiffuse ? 1.0 : surf0.roughness;
    res.normHitDist = NormHitDist(rawHitDist, primaryViewZ, roughnessForHit);
    res.rawSpecHitDist = res.isDiffuse ? 0.0
                                       : (rawHitDist >= NRD_BOUNCE_HITDIST_MISS * 0.5 ? 65504.0 : rawHitDist);
    if (res.isDiffuse) res.diffuse = channelRadiance; else res.specular = channelRadiance;
    res.volume = volRadiance;
    return res;
}

// 动画累积重投影：历史元数据(上一帧主命中viewZ)是否与当前命中点上一帧深度一致
bool AccumMetaMatches(float metaZ, bool isHit, float prevViewZ, float tol, float skyCut) {
    if (isHit) return metaZ > skyCut && abs(metaZ - prevViewZ) <= tol;
    return metaZ <= skyCut;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    const uint2 gid = tid.xy;
    if (gid.x >= uint(uResolution.x) || gid.y >= uint(uResolution.y)) return;

    const int2 pixel = int2(gid);
    const int sampleCount = clamp(uSamplesPerFrame, 1, 32);

    float3 sampleSum = float3(0.0, 0.0, 0.0);
    PrimaryHit primary0;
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
            primary0 = primary;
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
            gDlssDiffuseAlbedo[pixel] = float4(clamp(albedoGuide, float3(0.02, 0.02, 0.02), float3(1.0, 1.0, 1.0)), 1.0);
            gDlssSpecularAlbedo[pixel] = float4(primary.hit ? primary.specular : float3(0.5, 0.5, 0.5), 1.0);
            gDlssSpecHitDist[pixel] = max(sp.rawSpecHitDist, 0.0);

            float4 diffOut = float4(0.0, 0.0, 0.0, 0.0);
            float4 specOut = float4(0.0, 0.0, 0.0, 0.0);
            if (sp.lobeSelected) {
                float3 diffCh = sp.isDiffuse ? sp.diffuse : float3(0.0, 0.0, 0.0);
                float3 specCh = sp.isDiffuse ? float3(0.0, 0.0, 0.0) : sp.specular;
                // 体积散射不做albedo解调：统一并入镜面通道（NRD合成端对镜面通道不乘回albedo）
                specCh += sp.volume;
                if (AnyBad(diffCh)) diffCh = float3(0.0, 0.0, 0.0);
                if (AnyBad(specCh)) specCh = float3(0.0, 0.0, 0.0);
                diffCh = clamp(diffCh, float3(0.0, 0.0, 0.0), float3(RADIANCE_CLAMP, RADIANCE_CLAMP, RADIANCE_CLAMP));
                specCh = clamp(specCh, float3(0.0, 0.0, 0.0), float3(RADIANCE_CLAMP, RADIANCE_CLAMP, RADIANCE_CLAMP));
                if (diffCh.r + diffCh.g + diffCh.b > 0.0) {
                    const float3 demod = max(primary.albedo, float3(NRD_ALBEDO_DEMOD_MIN, NRD_ALBEDO_DEMOD_MIN, NRD_ALBEDO_DEMOD_MIN));
                    diffOut = PackNrdRadianceHitDist(diffCh / demod, sp.normHitDist);
                }
                if (specCh.r + specCh.g + specCh.b > 0.0) {
                    specOut = PackNrdRadianceHitDist(specCh, sp.normHitDist);
                }
            }
            gNrdDiffuse[pixel] = diffOut;
            gNrdSpecular[pixel] = specOut;
            float3 em = sp.emission;
            if (AnyBad(em)) em = float3(0.0, 0.0, 0.0);
            // a通道命中类型标记：0=天空/未命中，0.5=不透明命中，1.0=透射材质主命中（合成端绕过NRD）
            gNrdEmission[pixel] = float4(clamp(em, float3(0.0, 0.0, 0.0), float3(EMISSION_CLAMP, EMISSION_CLAMP, EMISSION_CLAMP)),
                                         sp.sky ? 0.0 : (sp.transmissive ? 1.0 : 0.5));
        }

        float3 color = sp.diffuse + sp.specular + sp.volume + sp.emission;
        if (AnyBad(color)) color = float3(0.0, 0.0, 0.0);
        color = clamp(color, float3(0.0, 0.0, 0.0), float3(RADIANCE_CLAMP, RADIANCE_CLAMP, RADIANCE_CLAMP));
        sampleSum += color;
    }

    // DLSS RR颜色输入：仅当前帧的spp平均线性HDR辐射度（时域累积由DLSS RR自己完成）
    float3 frameAvg = sampleSum / float(sampleCount);
    if (AnyBad(frameAvg)) frameAvg = float3(0.0, 0.0, 0.0);
    gDlssColor[pixel] = float4(clamp(frameAvg, float3(0.0, 0.0, 0.0), float3(65504.0, 65504.0, 65504.0)), 1.0);

    // ----------渐进累积：普通静态帧同像素累加；动画/刚体连续帧用逐像素运动向量重投影历史 ----------
    // 历史颜色/样本数来自上一帧双缓冲（gAccumPrev），元数据记录上一帧主命中的视图空间Z（天空为哨兵值）。
    // 重投影时校验“上一帧该像素看到的世界点”与当前命中点上一帧位置(prevPosition)是否一致，遮挡/出入画
    // 的像素不沿袭历史（重新计数），其余像素把上一帧累积样本重投影后与本帧样本相加 -> 相机静止时动画
    // 角色与静态场景一样可长时间收敛（1.3.0静态场景行为）。
    constexpr float kSkyMetaZ = -1.0e9;
    const float2 uvCenter = (float2(pixel) + 0.5) / uResolution;
    bool haveHistory = false;
    float4 histAccum = float4(0.0, 0.0, 0.0, 0.0);
    if (uSampleIndex > 0) {
        if (uReprojectAccum != 0) {
            float3 prevWorld = primary0.position;
            if (primary0.hit) {
                prevWorld = primary0.prevPosition;
                const bool validPrev = dot(prevWorld, prevWorld) > 1e-12 || dot(primary0.position, primary0.position) <= 1e-12;
                if (!validPrev) {
                    const uint base = primary0.instance * 4u;
                    const float4 c0 = gInstanceMotion[base + 0u];
                    const float4 c1 = gInstanceMotion[base + 1u];
                    const float4 c2 = gInstanceMotion[base + 2u];
                    const float4 c3 = gInstanceMotion[base + 3u];
                    prevWorld = c0.xyz * primary0.position.x + c1.xyz * primary0.position.y
                              + c2.xyz * primary0.position.z + c3.xyz;
                }
            }
            const float4 clipPrev = mul(uWorldToClipPrev, float4(prevWorld, 1.0));
            if (clipPrev.w > 1e-6) {
                const float2 uvPrev = (clipPrev.xy / clipPrev.w) * float2(0.5, -0.5) + 0.5;
                if (uvPrev.x >= 0.0 && uvPrev.x <= 1.0 && uvPrev.y >= 0.0 && uvPrev.y <= 1.0) {
                    const float prevViewZ = primary0.hit ? mul(uWorldToViewPrev, float4(prevWorld, 1.0)).z : 0.0;
                    const float tol = max(0.02, abs(prevViewZ) * 0.015);
                    const float skyCut = kSkyMetaZ * 0.5;
                    const float2 texel = 1.0 / uResolution;
                    const int2 maxPx = int2(uResolution) - int2(1, 1);
                    // 2x2双线性回采，但只混合深度与prevViewZ一致的纹素（带深度权重的历史重建）：
                    // 避免运动物体轮廓处把相邻背景/前景的历史颜色渗进当前表面（拖影）。
                    float wsum = 0.0;
                    const float2 t = uvPrev * uResolution - float2(0.5, 0.5);
                    const int2 basePx = int2(floor(t));
                    const float2 fr = t - float2(basePx);
                    [unroll]
                    for (int dy = 0; dy < 2; ++dy) {
                        [unroll]
                        for (int dx = 0; dx < 2; ++dx) {
                            const int2 px = clamp(basePx + int2(dx, dy), int2(0, 0), maxPx);
                            const float2 cuv = (float2(px) + 0.5) * texel;
                            const float m = gAccumMetaPrev.SampleLevel(cuv, 0.0);
                            if (AccumMetaMatches(m, primary0.hit, prevViewZ, tol, skyCut)) {
                                const float4 c = gAccumPrev.SampleLevel(cuv, 0.0);
                                if (c.a > 0.0 && c.a < 1.0e7) {
                                    const float wx = (dx == 1) ? fr.x : (1.0 - fr.x);
                                    const float wy = (dy == 1) ? fr.y : (1.0 - fr.y);
                                    const float w = wx * wy;
                                    histAccum += c * w;
                                    wsum += w;
                                }
                            }
                        }
                    }
                    if (wsum > 1e-4) {
                        histAccum /= wsum;
                        haveHistory = true;
                    } else {
                        // 细发丝/亚像素运动：上一帧同一表面点可能落在相邻像素，3x3内找深度匹配纹素
                        const int2 c0 = int2(floor(uvPrev * uResolution));
                        [unroll]
                        for (int oy = -1; oy <= 1 && !haveHistory; ++oy) {
                            [unroll]
                            for (int ox = -1; ox <= 1 && !haveHistory; ++ox) {
                                const int2 px = clamp(c0 + int2(ox, oy), int2(0, 0), maxPx);
                                const float2 cuv = (float2(px) + 0.5) * texel;
                                const float m = gAccumMetaPrev.SampleLevel(cuv, 0.0);
                                if (AccumMetaMatches(m, primary0.hit, prevViewZ, tol, skyCut)) {
                                    const float4 c = gAccumPrev.SampleLevel(cuv, 0.0);
                                    if (c.a > 0.0 && c.a < 1.0e7) {
                                        histAccum = c;
                                        haveHistory = true;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        } else {
            histAccum = gAccumPrev.SampleLevel(uvCenter, 0.0);
            haveHistory = histAccum.a > 0.0 && histAccum.a < 1.0e7;
        }
    }
    if (haveHistory) {
        gAccum[pixel] = float4(histAccum.rgb + sampleSum, histAccum.a + float(sampleCount));
    } else {
        gAccum[pixel] = float4(sampleSum, float(sampleCount));
    }
    // 当前帧元数据：主命中的当前视图空间Z；天空/未命中写哨兵
    float metaOut = kSkyMetaZ;
    if (primary0.hit) metaOut = mul(uWorldToView, float4(primary0.position, 1.0)).z;
    gAccumMeta[pixel] = metaOut;
}
