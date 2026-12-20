// resources/shaders/compute/rt_path_trace.glsl
// 渐进式路径追踪：迭代路径循环 + 次级射线 + 蒙特卡洛积分 + HDR 累积 +
// 漫反射贴图采样（纹理数组 + alpha 裁剪）+ 显式直接光采样（方向光/点光/聚光/面光）+
// 俄罗斯轮盘赌（Russian Roulette）+ 主命中引导数据写入（供 À-Trous 降噪）。
//
// SSBO 绑定约定（与 TLASBuffer::Bind、PathTracer 一致）：
//   binding 0: TLAS 节点数组   每节点 4 个 vec4 = 64 字节（RTBVHNode，root 为下标 0）
//   binding 1: TLAS 实例数组   每实例 uvec4 = (nodeOffset, triOffset, id, pad)
//   binding 2: BLAS 节点数组   每节点 4 个 vec4（TinyBVH BVH_GPU 节点布局，子引用于 BLAS 内相对下标）
//   binding 3: BLAS 三角形数组 每三角形 3 个 vec4：v0 / e1=v1-v0 / e2=v2-v0，e1.w 为全局材质索引位模式
//   binding 4: BLAS 三角形 UV  每三角形 3 个 vec2（uv0/uv1/uv2），槽位与三角形数组一致
//   binding 5: 材质数组        RTMaterial（std430，48 字节：diffuse/opacity/specular/shininess/emission/diffuseTexture）
//   binding 6: 灯光数组        GpuLight（std430，112 字节 = 7 个 vec4）
// 纹理采样器：
//   binding 0: sampler2DArray 漫反射纹理数组（层 0 为白色兜底，材质层索引 1 基；RGB 已线性化，A 保留）
// 图像绑定：
//   binding 7: HDR 累积图像      rgba32f，rgb = 辐射度总和（线性 HDR），a = 已累积样本数
//   binding 8: 引导图 法线+深度  rgba32f，rgb = 主命中世界法线（翻向射线侧），a = 主射线命中距离（未命中 -1）
//   binding 9: 引导图 反照率+命中 rgba32f，rgb = 主命中 albedo，a = 是否命中（1/0）

#version 460 core

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

struct GpuMaterial {
    vec3  diffuse;
    float opacity;
    vec3  specular;
    float shininess;
    vec3  emission;
    uint  diffuseTexture; // 纹理数组层索引（1 基），0 表示无贴图
};

struct GpuLight {
    vec4 positionType;
    vec4 direction;
    vec4 colorIntensity;
    vec4 attenuation;
    vec4 spot;
    vec4 areaRight;
    vec4 areaUp;
};

layout(std430, binding = 0) readonly buffer TLASNodeBuffer  { vec4 gTLASNodes[]; };
layout(std430, binding = 1) readonly buffer InstanceBuffer  { uvec4 gInstances[]; };
layout(std430, binding = 2) readonly buffer BLASNodeBuffer  { vec4 gBLASNodes[]; };
layout(std430, binding = 3) readonly buffer TriangleBuffer  { vec4 gTris[];  };
layout(std430, binding = 4) readonly buffer UVBuffer        { vec2 gUVs[];   };
layout(std430, binding = 5) readonly buffer MaterialBuffer  { GpuMaterial gMaterials[]; };
layout(std430, binding = 6) readonly buffer LightBuffer     { GpuLight gLights[]; };

layout(binding = 0) uniform sampler2DArray uTextures;
layout(rgba32f, binding = 0) uniform image2D gAccum;
layout(rgba32f, binding = 1) uniform image2D gGuideNormalDepth;
layout(rgba32f, binding = 2) uniform image2D gGuideAlbedo;

uniform vec3  uCamPos;
uniform vec3  uCamRight;
uniform vec3  uCamUp;
uniform vec3  uCamFront;
uniform float uTanHalfFovY;
uniform float uAspect;
uniform float uTMax;            // 远平面距离（超过视为未命中，转入环境辐射）
uniform vec2  uResolution;
uniform int   uSampleIndex;     // 本次调度前的已累积样本数（0 表示全新开始）
uniform int   uSamplesPerFrame; // 本次调度每像素追加的样本数（1..32）
uniform int   uMaxDepth;        // 迭代路径循环最大交互次数（含主射线命中）
uniform int   uMaterialCount;
uniform int   uLightCount;
uniform int   uEnableDirectLighting;
uniform int   uEnableRR;        // 俄罗斯轮盘赌开关
uniform int   uRRStartDepth;    // 从第几次命中（0 基，含主命中）开始使用轮盘赌
uniform vec3  uEnvSky;          // 逃逸方向向上时的环境辐射（线性 HDR）
uniform vec3  uEnvGround;       // 逃逸方向向下时的环境辐射

const uint  LEAF_FLAG = 0x80000000u;
const uint  TRI_MASK  = 0x00FFFFFFu;
const int   STACK_CAP = 64;
const int   TLAS_STACK_CAP = 48;
const float T_MIN     = 1e-4;
const float FAR_DIST  = 1e30;
const float PI        = 3.14159265358979323846;
const float INV_PI    = 0.31830988618379067154;
const float TWO_PI    = 6.28318530717958647692;
const float INV_TWO_PI = 0.15915494309189533577;
const float SURFACE_BIAS = 1e-3; // 次级射线/阴影射线起点沿表面法线偏移，避免自交
const float ALPHA_CUTOFF = 0.1;  // 与光栅着色器 discard 阈值一致

// ---------------- 伪随机数（PCG hash，按像素+样本索引确定性生成） ----------------
uint PCGHash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float Rand(inout uint state) {
    state = PCGHash(state);
    return float(state) * (1.0 / 4294967296.0);
}

uint MakeSeed(uvec2 pixel, uint sampleIndex) {
    uint h = PCGHash(pixel.x + 0x9e3779b9u * (pixel.y + 1u));
    return PCGHash(h ^ (sampleIndex * 0x85ebca6bu));
}

// ---------------- 工具函数 ----------------
vec3 SafeInvDir(vec3 d) {
    // 斜率分量接近 0 时夹到极小值并保留符号，避免 0*inf 产生 NaN 污染 slab 测试
    vec3 s = vec3(
        d.x >= 0.0 ? max(d.x, 1e-8) : min(d.x, -1e-8),
        d.y >= 0.0 ? max(d.y, 1e-8) : min(d.y, -1e-8),
        d.z >= 0.0 ? max(d.z, 1e-8) : min(d.z, -1e-8)
    );
    return 1.0 / s;
}

// 以 n 为 z 轴构建右手正交基（t, b, n）
void BuildONB(vec3 n, out vec3 t, out vec3 b) {
    const vec3 up = abs(n.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

struct HitInfo {
    float t;
    vec3  normal;
    uint  material;
    vec2  uv;
};

// 纹理 alpha（无贴图或材质索引越界时视为不透明）；用于 alpha 裁剪，光线可穿透枝叶镂空处
float MaterialAlpha(uint material, vec2 uv) {
    if (int(material) >= uMaterialCount) return 1.0;
    const GpuMaterial m = gMaterials[material];
    if (m.diffuseTexture == 0u) return 1.0;
    return texture(uTextures, vec3(uv, float(m.diffuseTexture))).a;
}

// 两级 BVH 遍历：外层 TLAS（实例包围盒，叶子为单实例索引）→ 内层该实例 BLAS（TinyBVH BVH_GPU 节点布局）。
// anyHit=true 时遇到第一个通过 alpha 裁剪的命中立即返回（阴影射线用）。
// alphaTest=true 时按纹理 alpha 跳过镂空三角形。
bool TraceScene(vec3 ro, vec3 rd, float tMax, bool anyHit, bool alphaTest, out HitInfo hit) {
    hit.t = tMax;
    hit.normal = vec3(0.0);
    hit.material = 0u;
    hit.uv = vec2(0.0);
    bool found = false;

    const vec3 invDir = SafeInvDir(rd);

    // ---------- 外层：TLAS ----------
    uint tstack[TLAS_STACK_CAP];
    int tsp = 0;
    uint tref = 0u; // TLAS root 固定为内部节点 0

    for (;;) {
        if ((tref & LEAF_FLAG) != 0u) {
            // 叶子：实例索引（低 31 位）
            const uint instIdx = tref & 0x7FFFFFFFu;
            const uvec4 inst = gInstances[instIdx];
            const uint nodeOff = inst.x; // BLAS 节点起始下标（节点单位）
            const uint triOff  = inst.y; // BLAS 三角形起始槽位（三角形单位）

            // ---------- 内层：实例 BLAS（世界空间三角形，TinyBVH GPU 节点布局） ----------
            uint bstack[STACK_CAP];
            int bsp = 0;
            uint bref = 0u; // BLAS 内相对节点下标

            for (;;) {
                if ((bref & LEAF_FLAG) != 0u) {
                    const uint primCount = (bref >> 24) & 127u;
                    const uint firstTri = bref & TRI_MASK;

                    for (uint i = 0u; i < primCount; ++i) {
                        const uint slot = triOff + firstTri + i;
                        const uint base = slot * 3u;
                        const vec3 v0 = gTris[base].xyz;
                        const vec3 e1 = gTris[base + 1u].xyz;
                        const vec3 e2 = gTris[base + 2u].xyz;

                        const vec3 pvec = cross(rd, e2);
                        const float det = dot(e1, pvec);
                        if (abs(det) < 1e-8) continue;
                        const float invDet = 1.0 / det;

                        const vec3 tvec = ro - v0;
                        const float baryU = dot(tvec, pvec) * invDet;
                        if (baryU < 0.0 || baryU > 1.0) continue;

                        const vec3 qvec = cross(tvec, e1);
                        const float baryV = dot(rd, qvec) * invDet;
                        if (baryV < 0.0 || baryU + baryV > 1.0) continue;

                        const float t = dot(e2, qvec) * invDet;
                        if (t > T_MIN && t < hit.t) {
                            const vec2 uv = gUVs[base].xy * (1.0 - baryU - baryV)
                                          + gUVs[base + 1u].xy * baryU
                                          + gUVs[base + 2u].xy * baryV;
                            const uint mi = floatBitsToUint(gTris[base + 1u].w);
                            if (alphaTest && MaterialAlpha(mi, uv) < ALPHA_CUTOFF) continue;

                            hit.t = t;
                            hit.normal = normalize(cross(e1, e2)); // 保持绕序方向，着色时再翻向射线一侧
                            hit.material = mi;
                            hit.uv = uv;
                            if (anyHit) return true;
                            found = true;
                        }
                    }

                    if (bsp == 0) break;
                    bref = bstack[--bsp];
                    continue;
                }

                // BLAS 内部节点（合并数组偏移 nodeOff + 相对下标）
                const uint nb = (nodeOff + bref) * 4u;
                const vec4 nl0 = gBLASNodes[nb + 0u]; // lmin, leftRef(bits)
                const vec4 nl1 = gBLASNodes[nb + 1u]; // lmax, rightRef(bits)
                const vec4 nr0 = gBLASNodes[nb + 2u]; // rmin
                const vec4 nr1 = gBLASNodes[nb + 3u]; // rmax
                const uint leftRef  = floatBitsToUint(nl0.w);
                const uint rightRef = floatBitsToUint(nl1.w);

                const vec3 t1a = (nl0.xyz - ro) * invDir;
                const vec3 t2a = (nl1.xyz - ro) * invDir;
                const float tminA = max(max(min(t1a.x, t2a.x), min(t1a.y, t2a.y)), min(t1a.z, t2a.z));
                const float tmaxA = min(min(max(t1a.x, t2a.x), max(t1a.y, t2a.y)), max(t1a.z, t2a.z));

                const vec3 t1b = (nr0.xyz - ro) * invDir;
                const vec3 t2b = (nr1.xyz - ro) * invDir;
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

        // TLAS 内部节点（节点内子引用为 TLAS 相对下标；叶子低 31 位为实例索引）
        const uint nb = tref * 4u;
        const vec4 nl0 = gTLASNodes[nb + 0u];
        const vec4 nl1 = gTLASNodes[nb + 1u];
        const vec4 nr0 = gTLASNodes[nb + 2u];
        const vec4 nr1 = gTLASNodes[nb + 3u];
        const uint leftRef  = floatBitsToUint(nl0.w);
        const uint rightRef = floatBitsToUint(nl1.w);

        const vec3 t1a = (nl0.xyz - ro) * invDir;
        const vec3 t2a = (nl1.xyz - ro) * invDir;
        const float tminA = max(max(min(t1a.x, t2a.x), min(t1a.y, t2a.y)), min(t1a.z, t2a.z));
        const float tmaxA = min(min(max(t1a.x, t2a.x), max(t1a.y, t2a.y)), max(t1a.z, t2a.z));

        const vec3 t1b = (nr0.xyz - ro) * invDir;
        const vec3 t2b = (nr1.xyz - ro) * invDir;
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
            tref = lidx; // 先进入较近一侧
            if (dist2 != FAR_DIST && tsp < TLAS_STACK_CAP) tstack[tsp++] = ridx;
        }
    }
    return found;
}

bool IntersectScene(vec3 ro, vec3 rd, float tMax, out HitInfo hit) {
    return TraceScene(ro, rd, tMax, false, true, hit);
}

bool OccludedScene(vec3 ro, vec3 rd, float tMax) {
    HitInfo ignored;
    return TraceScene(ro, rd, tMax, true, true, ignored);
}

// 逃逸射线环境辐射：按方向 y 分量在天空/地面之间平滑插值
vec3 EnvironmentRadiance(vec3 rd) {
    const float h = clamp(rd.y * 0.5 + 0.5, 0.0, 1.0);
    return mix(uEnvGround, uEnvSky, h);
}

// 材质反照率：有漫反射贴图时直接取纹理颜色（RGB 已线性化，与光栅着色器 albedo=texColor 一致），
// 否则使用材质常量 diffuse 颜色。
vec3 MaterialAlbedo(const GpuMaterial mat, vec2 uv) {
    if (mat.diffuseTexture != 0u) {
        return max(texture(uTextures, vec3(uv, float(mat.diffuseTexture))).rgb, vec3(0.0));
    }
    return max(mat.diffuse, vec3(0.0));
}

// 归一化 Phong 光泽瓣（峰值 1）：(n+1)/(2π) * cos^n α，α 为 wi 与反射方向 R 的夹角
float SpecularLobe(vec3 wi, vec3 R, float nExp) {
    return (nExp + 1.0) * INV_TWO_PI * pow(max(dot(wi, R), 0.0), nExp);
}

// 显式直接光采样（一次反弹对光源的下一事件估计）：
// 在全部灯光中均匀随机选一盏，生成朝向光源的方向，做阴影测试后按 BSDF * Le * cos / pdf 积分。
// 点/方向/聚光为 delta 光源（立体角 pdf=1）；面光按面积均匀采样并转换到立体角 pdf = r²/(A*|cosθ_L|)。
// 选择概率 1/uLightCount 计入分母，即贡献乘以灯数。返回单次样本的辐射度贡献。
vec3 SampleDirectLight(vec3 hitPos, vec3 N, vec3 V, vec3 R, float nExp,
                       vec3 albedo, vec3 specular, inout uint rng) {
    if (uEnableDirectLighting == 0 || uLightCount <= 0) return vec3(0.0);

    const int idx = min(int(Rand(rng) * float(uLightCount)), uLightCount - 1);
    const GpuLight L = gLights[idx];
    const int type = int(L.positionType.w);

    vec3 wi = vec3(0.0);
    vec3 Le = vec3(0.0);
    float lightDist = uTMax;
    float lightPdf = 1.0; // 光源方向采样在立体角上的 pdf
    bool valid = false;

    if (type == 0) {
        // 方向光：无限远处平行光，direction 为照射行进方向
        const vec3 d = L.direction.xyz;
        const float dl = length(d);
        if (dl > 1e-8) {
            wi = -d / dl;
            Le = L.colorIntensity.rgb;
            valid = true;
        }
    } else if (type == 1 || type == 2) {
        // 点光 / 聚光
        const vec3 toLight = L.positionType.xyz - hitPos;
        const float d2 = dot(toLight, toLight);
        if (d2 > 1e-8) {
            const float d = sqrt(d2);
            wi = toLight / d;
            const float atten = 1.0 / max(L.attenuation.x + L.attenuation.y * d + L.attenuation.z * d2, 1e-4);
            float spotFactor = 1.0;
            if (type == 2) {
                const vec3 sd = L.direction.xyz;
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
        // 矩形面光：均匀采样面积，双面发光，软阴影由面积自然形成
        const vec3 right = L.areaRight.xyz;
        const vec3 up = L.areaUp.xyz;
        const float hw = L.areaRight.w;
        const float hh = L.areaUp.w;
        const float area = 4.0 * hw * hh;
        if (area > 1e-8) {
            const vec2 ruv = vec2(Rand(rng), Rand(rng)) * 2.0 - 1.0;
            const vec3 p = L.positionType.xyz + right * (ruv.x * hw) + up * (ruv.y * hh);
            const vec3 toLight = p - hitPos;
            const float d2 = dot(toLight, toLight);
            if (d2 > 1e-8) {
                const float d = sqrt(d2);
                wi = toLight / d;
                const vec3 nL = cross(right, up);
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

    if (!valid) return vec3(0.0);
    const float ndl = dot(N, wi);
    if (ndl <= 0.0) return vec3(0.0);

    // 阴影射线：沿法线偏移起点，忽略 alpha 镂空面（与可见光线一致的透明裁剪在 OccludedScene 内完成）
    const vec3 shadowOrigin = hitPos + N * (SURFACE_BIAS * 2.0);
    const float shadowMax = lightDist - max(SURFACE_BIAS * 4.0, lightDist * 1e-4);
    if (shadowMax <= 1e-4 || OccludedScene(shadowOrigin, wi, shadowMax)) return vec3(0.0);

    const vec3 f = albedo * INV_PI + specular * SpecularLobe(wi, R, nExp);
    const float selectionPdf = 1.0 / float(uLightCount);
    const float totalPdf = max(lightPdf * selectionPdf, 1e-8);
    return (f * Le) * (ndl / totalPdf);
}

// ---------------- 路径积分：单条样本的蒙特卡洛估计 ----------------
// BSDF = 漫反射(Lambert, albedo/π) + 光泽反射(归一化 Phong 瓣, specular * (n+1)/(2π) * cos^n α)
// 两瓣用亮度比例作为选择概率组成单样本混合重要性采样，权重按完整混合 pdf 计算。
// Russian Roulette：深度达到 uRRStartDepth 后按吞吐量存活概率继续/终止并放大权重，保持无偏。
vec3 IntegratePath(vec3 ro, vec3 rd, inout uint rng) {
    vec3 radiance = vec3(0.0);
    vec3 throughput = vec3(1.0);
    const int depthLimit = clamp(uMaxDepth, 1, 64);
    const vec3 LUM = vec3(0.2126, 0.7152, 0.0722);

    for (int depth = 0; depth < 64; ++depth) {
        HitInfo hit;
        if (!IntersectScene(ro, rd, uTMax, hit)) {
            // 逃逸：环境辐射直接进入本路径
            radiance += throughput * EnvironmentRadiance(rd);
            break;
        }

        const vec3 hitPos = ro + rd * hit.t;
        uint mi = hit.material;
        if (uMaterialCount <= 0) break;
        if (int(mi) >= uMaterialCount) mi = 0u;
        const GpuMaterial mat = gMaterials[mi];
        const vec3 emission = max(mat.emission, vec3(0.0));
        const vec3 albedo = MaterialAlbedo(mat, hit.uv);
        const vec3 specular = max(mat.specular, vec3(0.0));

        // 命中点的自发光（按路径吞吐量加权）
        radiance += throughput * emission;

        // 双面几何：法线翻向射线来向一侧，保证着色在半空间内
        vec3 N = hit.normal;
        if (dot(N, rd) > 0.0) N = -N;
        const vec3 V = -rd;
        const float nExp = max(mat.shininess, 1.0);
        const vec3 R = reflect(-V, N); // V 指向相机；-V 指向表面，关于 N 反射得到镜面方向

        // 显式直接光采样（即使到达最大深度，最后一次命中仍计算光源直接照明）
        radiance += throughput * SampleDirectLight(hitPos, N, V, R, nExp, albedo, specular, rng);

        // 到达最大交互次数后停止扩展
        if (depth + 1 >= depthLimit) break;

        const float lumD = dot(albedo, LUM);
        const float lumS = dot(specular, LUM);
        if (lumD + lumS <= 1e-8) break;

        // 两瓣的选择概率、反射方向与指数
        const float pD = lumD / (lumD + lumS);
        const float pS = 1.0 - pD;

        vec3 wi;
        if (Rand(rng) >= pS) {
            // 漫反射瓣：余弦加权半球采样，pdf = cosθ/π
            const float u1 = Rand(rng);
            const float u2 = Rand(rng);
            const float r = sqrt(u1);
            const float phi = TWO_PI * u2;
            vec3 T, B;
            BuildONB(N, T, B);
            wi = normalize(T * (r * cos(phi)) + B * (r * sin(phi)) + N * sqrt(max(0.0, 1.0 - u1)));
        } else {
            // 光泽瓣：绕反射方向 R 的余弦幂分布采样，cosα = u1^(1/(n+1))
            // pdf = (n+1)/(2π) * cos^n α
            const float u1 = Rand(rng);
            const float u2 = Rand(rng);
            const float cosA = pow(u1, 1.0 / (nExp + 1.0));
            const float sinA = sqrt(max(0.0, 1.0 - cosA * cosA));
            const float phi = TWO_PI * u2;
            vec3 T, B;
            BuildONB(R, T, B);
            wi = normalize(T * (sinA * cos(phi)) + B * (sinA * sin(phi)) + R * cosA);
        }

        const float cosTheta = dot(N, wi);
        if (cosTheta <= 1e-6) break; // 采样到表面下方，贡献为 0，终止此路径

        // 完整混合 pdf 与两瓣 BRDF 求值（即使未选中另一瓣也要加入分母/分子，保持无偏）
        const float lobeS = SpecularLobe(wi, R, nExp);
        const float pdfD = cosTheta * INV_PI;
        const float pdf = max(pD * pdfD + pS * lobeS, 1e-8);

        const vec3 fD = albedo * INV_PI;
        const vec3 fS = specular * lobeS;
        const vec3 weight = (fD + fS) * (cosTheta / pdf);
        throughput *= weight;

        // Russian Roulette：以吞吐量亮度作为存活概率（夹在 [0.05, 0.95]），失败则终止路径，
        // 成功则用 1/p 放大剩余吞吐量，保持蒙特卡洛无偏。
        if (uEnableRR != 0 && depth >= uRRStartDepth) {
            const float pSurvive = clamp(
                max(throughput.r, max(throughput.g, throughput.b)), 0.05, 0.95);
            if (Rand(rng) >= pSurvive) break;
            throughput /= pSurvive;
        }

        if (max(throughput.r, max(throughput.g, throughput.b)) < 1e-5) break;

        // 生成下一次迭代的次级射线（沿着色法线偏移起点避免自交）
        ro = hitPos + N * SURFACE_BIAS;
        rd = wi;
    }

    return radiance;
}

void main() {
    const uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= uint(uResolution.x) || gid.y >= uint(uResolution.y)) return;

    const ivec2 pixel = ivec2(gid);
    const int sampleCount = clamp(uSamplesPerFrame, 1, 32);

    vec3 sampleSum = vec3(0.0);
    for (int s = 0; s < sampleCount; ++s) {
        const uint sampleIdx = uint(uSampleIndex + s);
        uint rng = MakeSeed(gid, sampleIdx);

        // 每样本在像素内随机抖动，等价于像素面积上的蒙特卡洛积分（抗锯齿）
        const vec2 jitter = vec2(Rand(rng), Rand(rng));
        const vec2 ndc = ((vec2(gid) + jitter) / uResolution) * 2.0 - 1.0;
        const vec3 rd = normalize(
            uCamFront
            + uCamRight * (ndc.x * uAspect * uTanHalfFovY)
            + uCamUp    * (ndc.y * uTanHalfFovY)
        );

        // 重置后首帧写入引导图（主命中法线/深度/albedo），供 À-Trous 降噪做边缘停止
        if (s == 0 && uSampleIndex == 0) {
            HitInfo gh;
            if (IntersectScene(uCamPos, rd, uTMax, gh)) {
                uint gmi = gh.material;
                if (uMaterialCount <= 0) gmi = 0u;
                else if (int(gmi) >= uMaterialCount) gmi = 0u;
                const GpuMaterial gmat = gMaterials[gmi];
                vec3 gN = gh.normal;
                if (dot(gN, rd) > 0.0) gN = -gN;
                imageStore(gGuideNormalDepth, pixel, vec4(gN, gh.t));
                imageStore(gGuideAlbedo, pixel, vec4(MaterialAlbedo(gmat, gh.uv), 1.0));
            } else {
                imageStore(gGuideNormalDepth, pixel, vec4(0.0, 0.0, 0.0, -1.0));
                imageStore(gGuideAlbedo, pixel, vec4(0.0, 0.0, 0.0, 0.0));
            }
        }

        vec3 color = IntegratePath(uCamPos, rd, rng);
        if (any(isnan(color)) || any(isinf(color))) color = vec3(0.0);
        color = clamp(color, vec3(0.0), vec3(32.0)); // 单样本 HDR 上限（萤火虫保护，仍保留 HDR 范围）
        sampleSum += color;
    }

    // HDR 累积：新一段从当前样本开始，否则与上一帧总和相加；alpha 记录总样本数
    vec4 prev = imageLoad(gAccum, pixel);
    if (uSampleIndex == 0) {
        imageStore(gAccum, pixel, vec4(sampleSum, float(sampleCount)));
    } else {
        imageStore(gAccum, pixel, vec4(prev.rgb + sampleSum, prev.a + float(sampleCount)));
    }
}
