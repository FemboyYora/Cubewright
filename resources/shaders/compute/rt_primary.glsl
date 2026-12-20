// resources/shaders/compute/rt_primary.glsl
// 主射线求交（调试版）：每像素从相机发一条主射线，遍历 TLAS/BLAS 两级加速结构，
// 使用 Möller-Trumbore 求最近交点，并把结果写入两张 rgba32f 图像 + 统计计数 SSBO。
//
// SSBO 绑定约定（见 RT::TLASBuffer::Bind 与 RT::DebugRenderer）：
//   binding 0: TLAS 节点数组   每节点 4 个 vec4 = 64 字节（root 为下标 0）
//   binding 1: TLAS 实例数组   每实例 uvec4 = (nodeOffset, triOffset, id, pad)
//   binding 2: BLAS 节点数组   每节点 4 个 vec4（TinyBVH BVH_GPU 节点布局）
//   binding 3: BLAS 三角形数组 每三角形 3 个 vec4：v0 / e1=v1-v0 / e2=v2-v0
//   binding 4: BLAS UV 数组    每三角形 3 个 vec2（此调试着色器仅声明以保持绑定编号一致）
//   binding 5: 统计计数        uint[4] = { 内部节点访问, 盒测试, 三角形测试, 命中像素 }
// 图像绑定：
//   binding 6: 主结果 rgba32f  rgb = 世界空间几何法线(单位向量, 未命中为0), a = 命中距离 t (未命中 -1)
//   binding 7: 调试数据 rgba32f r = 访问内部节点数, g = 子 AABB 测试数, b = 三角形测试数, a = 命中材质索引(未命中 -1)

#version 460 core

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(std430, binding = 0) readonly buffer TLASNodeBuffer  { vec4 gTLASNodes[]; };
layout(std430, binding = 1) readonly buffer InstanceBuffer  { uvec4 gInstances[]; };
layout(std430, binding = 2) readonly buffer BLASNodeBuffer  { vec4 gBLASNodes[]; };
layout(std430, binding = 3) readonly buffer TriangleBuffer  { vec4 gTris[]; };
layout(std430, binding = 4) readonly buffer UVBuffer        { vec2 gUVs[]; };
layout(std430, binding = 5) buffer StatsBuffer              { uint gStats[4]; };

layout(rgba32f, binding = 6) writeonly uniform image2D gImagePrimary;
layout(rgba32f, binding = 7) writeonly uniform image2D gImageStats;

uniform vec3  uCamPos;
uniform vec3  uCamRight;
uniform vec3  uCamUp;
uniform vec3  uCamFront;
uniform float uTanHalfFovY;
uniform float uAspect;
uniform float uTMax;        // 远平面距离（超过视为未命中）
uniform vec2  uResolution;

const uint  LEAF_FLAG = 0x80000000u; // 子引用最高位：1 = 叶子
const uint  TRI_MASK  = 0x00FFFFFFu; // BLAS 叶子低 24 位：首个三角形槽位
const int   STACK_CAP = 64;          // BLAS 遍历栈深度上限
const int   TLAS_STACK_CAP = 48;     // TLAS 遍历栈深度上限
const float T_MIN     = 1e-5;        // 命中距离下限，避免自交
const float FAR_DIST  = 1e30;

shared uint sNodes;
shared uint sBoxes;
shared uint sTris;
shared uint sHits;

vec3 SafeInvDir(vec3 d) {
    // 斜率分量接近 0 时夹到极小值并保留符号，避免 0*inf 产生 NaN 污染 slab 测试
    vec3 s = vec3(
        d.x >= 0.0 ? max(d.x, 1e-8) : min(d.x, -1e-8),
        d.y >= 0.0 ? max(d.y, 1e-8) : min(d.y, -1e-8),
        d.z >= 0.0 ? max(d.z, 1e-8) : min(d.z, -1e-8)
    );
    return 1.0 / s;
}

void main() {
    const uvec2 gid = gl_GlobalInvocationID.xy;
    const ivec2 pixel = ivec2(gid);
    const bool inBounds = gid.x < uint(uResolution.x) && gid.y < uint(uResolution.y);

    uint nodesVisited = 0u;
    uint boxTests = 0u;
    uint triTests = 0u;
    bool hit = false;
    float bestT = uTMax;
    vec3 bestN = vec3(0.0);
    uint bestMaterial = 0u;

    if (inBounds) {
        // ---------- 主射线生成：像素中心 → NDC → 相机基向量 ----------
        vec2 ndc = (vec2(gid) + 0.5) / uResolution * 2.0 - 1.0;
        vec3 rd = normalize(
            uCamFront
            + uCamRight * (ndc.x * uAspect * uTanHalfFovY)
            + uCamUp    * (ndc.y * uTanHalfFovY)
        );
        const vec3 ro = uCamPos;
        const vec3 invDir = SafeInvDir(rd);

        // ---------- 外层：TLAS（实例包围盒 BVH，叶子为实例索引） ----------
        uint tstack[TLAS_STACK_CAP];
        int tsp = 0;
        uint tref = 0u;

        for (;;) {
            if ((tref & LEAF_FLAG) != 0u) {
                const uint instIdx = tref & 0x7FFFFFFFu;
                const uvec4 inst = gInstances[instIdx];
                const uint nodeOff = inst.x;
                const uint triOff = inst.y;

                // ---------- 内层：实例 BLAS（TinyBVH BVH_GPU 节点布局） ----------
                uint bstack[STACK_CAP];
                int bsp = 0;
                uint bref = 0u;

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

                            ++triTests;
                            // 双面 Möller-Trumbore：不剔除背面（法线保持绕序方向，便于排查绕序）
                            const vec3 pvec = cross(rd, e2);
                            const float det = dot(e1, pvec);
                            if (abs(det) < 1e-8) continue;
                            const float invDet = 1.0 / det;

                            const vec3 tvec = ro - v0;
                            const float u = dot(tvec, pvec) * invDet;
                            if (u < 0.0 || u > 1.0) continue;

                            const vec3 qvec = cross(tvec, e1);
                            const float v = dot(rd, qvec) * invDet;
                            if (v < 0.0 || u + v > 1.0) continue;

                            const float t = dot(e2, qvec) * invDet;
                            if (t > T_MIN && t < bestT) {
                                bestT = t;
                                bestN = normalize(cross(e1, e2));
                                bestMaterial = floatBitsToUint(gTris[base + 1u].w);
                                hit = true;
                            }
                        }

                        if (bsp == 0) break;
                        bref = bstack[--bsp];
                        continue;
                    }

                    // BLAS 内部节点
                    ++nodesVisited;
                    const uint nb = (nodeOff + bref) * 4u;
                    const vec4 nl0 = gBLASNodes[nb + 0u];
                    const vec4 nl1 = gBLASNodes[nb + 1u];
                    const vec4 nr0 = gBLASNodes[nb + 2u];
                    const vec4 nr1 = gBLASNodes[nb + 3u];
                    const uint leftRef = floatBitsToUint(nl0.w);
                    const uint rightRef = floatBitsToUint(nl1.w);

                    const vec3 t1a = (nl0.xyz - ro) * invDir;
                    const vec3 t2a = (nl1.xyz - ro) * invDir;
                    const float tminA = max(max(min(t1a.x, t2a.x), min(t1a.y, t2a.y)), min(t1a.z, t2a.z));
                    const float tmaxA = min(min(max(t1a.x, t2a.x), max(t1a.y, t2a.y)), max(t1a.z, t2a.z));

                    const vec3 t1b = (nr0.xyz - ro) * invDir;
                    const vec3 t2b = (nr1.xyz - ro) * invDir;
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

            // TLAS 内部节点
            ++nodesVisited;
            const uint nb = tref * 4u;
            const vec4 nl0 = gTLASNodes[nb + 0u];
            const vec4 nl1 = gTLASNodes[nb + 1u];
            const vec4 nr0 = gTLASNodes[nb + 2u];
            const vec4 nr1 = gTLASNodes[nb + 3u];
            const uint leftRef = floatBitsToUint(nl0.w);
            const uint rightRef = floatBitsToUint(nl1.w);

            const vec3 t1a = (nl0.xyz - ro) * invDir;
            const vec3 t2a = (nl1.xyz - ro) * invDir;
            const float tminA = max(max(min(t1a.x, t2a.x), min(t1a.y, t2a.y)), min(t1a.z, t2a.z));
            const float tmaxA = min(min(max(t1a.x, t2a.x), max(t1a.y, t2a.y)), max(t1a.z, t2a.z));

            const vec3 t1b = (nr0.xyz - ro) * invDir;
            const vec3 t2b = (nr1.xyz - ro) * invDir;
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

        // ---------- 写出本像素的调试数据 ----------
        imageStore(
            gImagePrimary, pixel,
            hit ? vec4(bestN, bestT) : vec4(0.0, 0.0, 0.0, -1.0)
        );
        imageStore(
            gImageStats, pixel,
            vec4(
                float(nodesVisited),
                float(boxTests),
                float(triTests),
                hit ? float(bestMaterial) : -1.0
            )
        );
    }

    // ---------- 工作组归约 → 全局统计（每工作组每计数器仅 1 次全局原子加） ----------
    if (gl_LocalInvocationIndex == 0u) {
        sNodes = 0u; sBoxes = 0u; sTris = 0u; sHits = 0u;
    }
    barrier();

    if (inBounds) {
        atomicAdd(sNodes, nodesVisited);
        atomicAdd(sBoxes, boxTests);
        atomicAdd(sTris, triTests);
        if (hit) atomicAdd(sHits, 1u);
    }
    barrier();

    if (gl_LocalInvocationIndex == 0u) {
        atomicAdd(gStats[0], sNodes);
        atomicAdd(gStats[1], sBoxes);
        atomicAdd(gStats[2], sTris);
        atomicAdd(gStats[3], sHits);
    }
}
