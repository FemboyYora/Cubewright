// src/graphics/ray_tracing/bvh.cpp
// TinyBVH单翻译单元实现入口+场景两级加速结构（TLAS/BLAS）的CPU构建（在IO线程调用）。
// 本文件以-O2 -mavx2 -mfma编译并跳过预编译头，避免指令集扩展泄漏到其他翻译单元。
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <string>
#include <unordered_map>
#include <vector>

#include "kits/glm.h"
#include "kits/strings.h"
#include "graphics/ray_tracing/bvh.h"

#define TINYBVH_IMPLEMENTATION
#include "tinybvh/tiny_bvh.h"

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {
namespace {

using TinyGPUBVH = tinybvh::BVH_GPU; // 公开别名=impl::BVH_GPU<float,uint32_t>
using TinyNode = TinyGPUBVH::BVHNode;

static_assert(sizeof(RTVec4) == sizeof(tinybvh::bvhvec4),
              "RTVec4 必须与 tinybvh::bvhvec4 保持相同大小");
static_assert(alignof(RTVec4) == alignof(tinybvh::bvhvec4),
              "RTVec4 必须与 tinybvh::bvhvec4 保持相同对齐");
static_assert(sizeof(RTBVHNode) == sizeof(TinyNode),
              "RTBVHNode 必须与 TinyBVH 的 GPU 节点大小一致");
// TinyBVH的Vec3只按4字节对齐；RTBVHNode为匹配SSBO的vec4访问提升到16字节对齐。
static_assert(sizeof(RTBVHNode) == 64, "RTBVHNode 必须为 64 字节");
static_assert(alignof(RTBVHNode) == 16, "RTBVHNode 必须 16 字节对齐");
static_assert(offsetof(RTBVHNode, lminLeft) == offsetof(TinyNode, lmin),
              "RTBVHNode::lminLeft 偏移不一致");
static_assert(offsetof(RTBVHNode, lmaxRight) == offsetof(TinyNode, lmax),
              "RTBVHNode::lmaxRight 偏移不一致");
static_assert(offsetof(RTBVHNode, rminTri) == offsetof(TinyNode, rmin),
              "RTBVHNode::rminTri 偏移不一致");
static_assert(offsetof(RTBVHNode, rmaxFirst) == offsetof(TinyNode, rmax),
              "RTBVHNode::rmaxFirst 偏移不一致");
static_assert(sizeof(RTInstance) == sizeof(uint32_t) * 4, "RTInstance 必须为 16 字节（uvec4）");

inline uint32_t BitcastU32(float v) {
    uint32_t u = 0;
    std::memcpy(&u, &v, sizeof(u));
    return u;
}

inline float BitcastFloat(uint32_t u) {
    float v = 0.0f;
    std::memcpy(&v, &u, sizeof(v));
    return v;
}

// TLAS叶子引用：最高位1，低31位为实例索引（与BLAS叶子编码区分，由着色器按层级解释）。
constexpr uint32_t kTLASLeafFlag = 0x80000000u;

struct RefBounds {
    uint32_t ref = 0;
    RTBounds bounds;
};

struct TLASBuildContext {
    std::vector<RTBVHNode>& nodes;
    std::vector<uint32_t>& order;
    const std::vector<RTBounds>& bounds;
    size_t maxDepth = 0;
};

vec3 Centroid(const RTBounds& b) {
    return (b.min + b.max) * 0.5f;
}

RTBounds MergeBounds(const RTBounds& a, const RTBounds& b) {
    if (!a.valid) return b;
    if (!b.valid) return a;
    RTBounds out;
    out.min = glm::min(a.min, b.min);
    out.max = glm::max(a.max, b.max);
    out.valid = true;
    return out;
}

// 中位数分割构建TLAS（实例规模通常为几十到几百，nth_element已足够且构建很快）。
// 返回该子树根引用与包围盒；内部节点在nodes中的下标即返回ref（叶子直接返回叶子引用）。
RefBounds BuildTLASNode(TLASBuildContext& ctx, size_t begin, size_t end, size_t depth) {
    if (depth > ctx.maxDepth) ctx.maxDepth = depth;

    if (end - begin == 1) {
        const uint32_t idx = ctx.order[begin];
        return RefBounds{kTLASLeafFlag | (idx & 0x7FFFFFFFu), ctx.bounds[idx]};
    }

    vec3 cmin(std::numeric_limits<float>::max());
    vec3 cmax(std::numeric_limits<float>::lowest());
    for (size_t i = begin; i < end; ++i) {
        const vec3 c = Centroid(ctx.bounds[ctx.order[i]]);
        cmin = glm::min(cmin, c);
        cmax = glm::max(cmax, c);
    }
    const vec3 ext = cmax - cmin;
    int axis = 0;
    if (ext.y > ext.x && ext.y >= ext.z) axis = 1;
    else if (ext.z > ext.x && ext.z > ext.y) axis = 2;

    const size_t mid = begin + (end - begin) / 2;
    std::nth_element(ctx.order.begin() + static_cast<std::ptrdiff_t>(begin),
                     ctx.order.begin() + static_cast<std::ptrdiff_t>(mid),
                     ctx.order.begin() + static_cast<std::ptrdiff_t>(end),
                     [&ctx, axis](uint32_t a, uint32_t b) {
                         const vec3 ca = Centroid(ctx.bounds[a]);
                         const vec3 cb = Centroid(ctx.bounds[b]);
                         return (&ca.x)[axis] < (&cb.x)[axis];
                     });

    const uint32_t nodeIndex = static_cast<uint32_t>(ctx.nodes.size());
    ctx.nodes.emplace_back();

    const RefBounds left = BuildTLASNode(ctx, begin, mid, depth + 1);
    const RefBounds right = BuildTLASNode(ctx, mid, end, depth + 1);

    RTBVHNode& node = ctx.nodes[nodeIndex];
    node.lminLeft = RTVec4(left.bounds.min.x, left.bounds.min.y, left.bounds.min.z,
                           BitcastFloat(left.ref));
    node.lmaxRight = RTVec4(left.bounds.max.x, left.bounds.max.y, left.bounds.max.z,
                            BitcastFloat(right.ref));
    node.rminTri = RTVec4(right.bounds.min.x, right.bounds.min.y, right.bounds.min.z, 0.0f);
    node.rmaxFirst = RTVec4(right.bounds.max.x, right.bounds.max.y, right.bounds.max.z, 0.0f);

    return RefBounds{nodeIndex, MergeBounds(left.bounds, right.bounds)};
}

} // namespace

void GeometryTLAS::Clear() {
    std::vector<RTBVHNode>().swap(m_tlasNodes);
    std::vector<RTInstance>().swap(m_instances);
    std::vector<RTInstanceSnapshot>().swap(m_instanceSnapshots);
    std::vector<RTBVHNode>().swap(m_blasNodes);
    std::vector<RTVec4>().swap(m_blasTriangles);
    std::vector<RTVec2>().swap(m_blasUVs);
    std::vector<RTVec4>().swap(m_blasNormals);
    std::vector<RTVec4>().swap(m_blasTangents);
    std::vector<RTVec4>().swap(m_blasPrevPositions);
    m_hwTriangleVertices.reset();
    std::vector<uint32_t>().swap(m_hwInstTriOffsets);
    std::vector<uint32_t>().swap(m_hwInstTriCounts);
    m_stats = TLASStats{};
    m_ready = false;
}

void GeometryTLAS::Build(const GeometrySnapshot& geometry, bool buildCpuBvh) {
    Clear();
    const auto start = std::chrono::steady_clock::now();

    const std::vector<GeometryInstance>& geometryInstances = geometry.GetInstances();
    const std::vector<RTVec4>& sourceVertices = geometry.GetTriangleVertices();
    const std::vector<uint32_t>& sourceMaterials = geometry.GetTriangleMaterialIndices();
    const std::vector<RTVec2>& sourceUVs = geometry.GetTriangleUVs();
    const std::vector<RTVec4>& sourceNormals = geometry.GetTriangleNormals();
    const std::vector<RTVec4>& sourceTangents = geometry.GetTriangleTangents();
    const bool hasSourceTangents = sourceTangents.size() == sourceVertices.size();
    const std::vector<RTVec4>& sourcePrevPositions = geometry.GetTrianglePrevPositions();
    const bool hasSourcePrevPositions = sourcePrevPositions.size() == sourceVertices.size();

    if (geometryInstances.empty() || sourceVertices.empty()) {
        m_ready = true;
        m_stats.buildMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        if (DEBUG_INFO_LV > 0) {
            std::cout << "[RT] 场景TLAS/BLAS: 场景无有效实例/三角形，跳过构建" << std::endl;
        }
        return;
    }

    // ----------1.逐实例构建BLAS（TinyBVH BVH_GPU，世界空间三角形）----------
    std::vector<RTBounds> instanceBounds;
    instanceBounds.reserve(geometryInstances.size());
    m_instances.reserve(geometryInstances.size());

    size_t validPrimTotal = 0;
    std::vector<float> hwVertsAccum; // 硬件光追路径：直接累积展开顶点（缓存块memcpy/兜底计算）
    if (!buildCpuBvh) hwVertsAccum.reserve(static_cast<size_t>(sourceMaterials.size()) * 9);
    // 预留总容量：避免逐实例插入时反复扩容，也避免resize的零初始化额外写带宽
    m_instances.reserve(geometryInstances.size());
    m_instanceSnapshots.reserve(geometryInstances.size());
    m_blasTriangles.reserve(sourceVertices.size());
    m_blasUVs.reserve(sourceUVs.size());
    m_blasNormals.reserve(sourceNormals.size());
    m_blasTangents.reserve(sourceTangents.size());
    m_blasPrevPositions.reserve(sourceVertices.size());
    const bool hasSourceUVs = sourceUVs.size() >= sourceMaterials.size() * 3;
    const bool hasSourceNormals = sourceNormals.size() >= sourceMaterials.size() * 3;

    for (size_t instIdx = 0; instIdx < geometryInstances.size(); ++instIdx) {
        const GeometryInstance& srcInst = geometryInstances[instIdx];
        if (srcInst.triangleCount == 0 || srcInst.firstTriangle >= sourceMaterials.size()) continue;
        const size_t triCount = std::min(srcInst.triangleCount,
                                         sourceMaterials.size() - srcInst.firstTriangle);
        if (triCount == 0) continue;
        if (sourceVertices.size() < (srcInst.firstTriangle + triCount) * 3) continue;

        // 单个BLAS叶子三角形槽位只有24位（与TinyBVH BVH_GPU叶子编码一致）
        if (triCount > 0xFFFFFFu) {
            std::cerr << "[RT] 场景TLAS/BLAS: 实例 " << instIdx << " 三角形数超过 24 位上限 ("
                      << triCount << ")，已跳过该实例" << std::endl;
            continue;
        }

        const RTVec4* srcTriVerts = &sourceVertices[srcInst.firstTriangle * 3];
        const uint32_t triOffset = static_cast<uint32_t>(m_blasTriangles.size() / 3);
        uint32_t nodeOffset = 0;
        // 硬件光追路径可直接复用几何快照缓存块中预打包的三角形/展开顶点（静态实例跨帧零重算）
        const GeometryModelCacheBlock* cachedBlock =
            (!buildCpuBvh && srcInst.cacheBlock && srcInst.cacheBlock->TriangleCount() == triCount)
                ? srcInst.cacheBlock.get() : nullptr;
        if (!buildCpuBvh) {
            if (cachedBlock) {
                m_blasTriangles.insert(m_blasTriangles.end(),
                                       cachedBlock->packedTris.begin(),
                                       cachedBlock->packedTris.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(triCount) * 3));
                hwVertsAccum.insert(hwVertsAccum.end(),
                                    cachedBlock->hwVerts.begin(),
                                    cachedBlock->hwVerts.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(triCount) * 9));
            } else {
                m_blasTriangles.resize(static_cast<size_t>(triOffset + triCount) * 3);
                RTVec4* dstTri = &m_blasTriangles[static_cast<size_t>(triOffset) * 3];
                // 兜底：无缓存块时按原逻辑现场打包
                for (size_t i = 0; i < triCount; ++i) {
                    const RTVec4& p0 = srcTriVerts[i * 3 + 0];
                    const RTVec4& p1 = srcTriVerts[i * 3 + 1];
                    const RTVec4& p2 = srcTriVerts[i * 3 + 2];
                    dstTri[i * 3 + 0] = RTVec4(p0.x, p0.y, p0.z, BitcastFloat(static_cast<uint32_t>(i)));
                    dstTri[i * 3 + 1] = RTVec4(p1.x - p0.x, p1.y - p0.y, p1.z - p0.z, 0.0f);
                    dstTri[i * 3 + 2] = RTVec4(p2.x - p0.x, p2.y - p0.y, p2.z - p0.z, 0.0f);
                    const size_t hwOff = hwVertsAccum.size();
                    hwVertsAccum.resize(hwOff + 9);
                    float* out = hwVertsAccum.data() + hwOff;
                    out[0] = p0.x; out[1] = p0.y; out[2] = p0.z;
                    out[3] = p1.x; out[4] = p1.y; out[5] = p1.z;
                    out[6] = p2.x; out[7] = p2.y; out[8] = p2.z;
                }
            }
        } else {
            TinyGPUBVH gpuBvh;
            gpuBvh.Build(reinterpret_cast<const tinybvh::bvhvec4*>(srcTriVerts),
                         static_cast<uint32_t>(triCount));

            const size_t nodeCount = static_cast<size_t>(gpuBvh.usedNodes);
            const bool tinyFailed = (!gpuBvh.bvhNode || nodeCount == 0 || !gpuBvh.orderedVerts.data);
            // 单面片/零厚度平面等极退化模型有时会让TinyBVH返回空节点；
            // 对 ≤127个三角形退化为单叶BLAS（根内部节点左子为全部三角形的叶子，右子为空叶），
            // 保证拆分后的独立平面模型（地毯/标牌/挂毯等）仍可参与路径追踪。
            if (tinyFailed && triCount > 127u) {
                std::cerr << "[RT] 场景TLAS/BLAS: 实例 " << instIdx
                          << " TinyBVH 未返回有效节点/三角形，已跳过" << std::endl;
                continue;
            }

            // 追加BLAS节点（子引用保持BLAS内相对下标，着色器访问时加nodeOffset）
            nodeOffset = static_cast<uint32_t>(m_blasNodes.size());
            if (tinyFailed) {
                const RTBounds& bb = srcInst.bounds;
                const uint32_t allLeafRef = 0x80000000u | (static_cast<uint32_t>(triCount) << 24) | 0u;
                RTBVHNode root{};
                root.lminLeft = RTVec4(bb.min.x, bb.min.y, bb.min.z, BitcastFloat(allLeafRef));
                root.lmaxRight = RTVec4(bb.max.x, bb.max.y, bb.max.z, BitcastFloat(0x80000000u)); // 空右叶
                root.rminTri = RTVec4(bb.min.x, bb.min.y, bb.min.z, 0.0f);
                root.rmaxFirst = RTVec4(bb.max.x, bb.max.y, bb.max.z, 0.0f);
                m_blasNodes.push_back(root);
                // 按着色器约定的v0/e1/e2格式写入未重排的三角形，w存原三角形下标
                m_blasTriangles.resize(static_cast<size_t>(triOffset + triCount) * 3);
                RTVec4* dstTri = &m_blasTriangles[static_cast<size_t>(triOffset) * 3];
                for (size_t i = 0; i < triCount; ++i) {
                    const RTVec4& p0 = srcTriVerts[i * 3 + 0];
                    const RTVec4& p1 = srcTriVerts[i * 3 + 1];
                    const RTVec4& p2 = srcTriVerts[i * 3 + 2];
                    dstTri[i * 3 + 0] = RTVec4(p0.x, p0.y, p0.z, BitcastFloat(static_cast<uint32_t>(i)));
                    dstTri[i * 3 + 1] = RTVec4(p1.x - p0.x, p1.y - p0.y, p1.z - p0.z, 0.0f);
                    dstTri[i * 3 + 2] = RTVec4(p2.x - p0.x, p2.y - p0.y, p2.z - p0.z, 0.0f);
                }
            } else {
                m_blasNodes.resize(nodeOffset + nodeCount);
                std::memcpy(&m_blasNodes[nodeOffset], gpuBvh.bvhNode, nodeCount * sizeof(RTBVHNode));

                // 追加重排后的三角形（每三角形3个RTVec4：v0/e1/e2）
                m_blasTriangles.resize(static_cast<size_t>(triOffset + triCount) * 3);
                std::memcpy(&m_blasTriangles[static_cast<size_t>(triOffset) * 3],
                            gpuBvh.orderedVerts.data, triCount * 3 * sizeof(RTVec4));
            }
        }

        // 追加角点UV/角点平滑法线/切线/上一帧世界坐标
        if (cachedBlock) {
            // 硬件直拷路径：快照数组按实例顺序连续存储，直接整块拷贝（与缓存块三角形顺序一一对应）
            const size_t srcCorner = srcInst.firstTriangle * 3;
            const size_t cornerCount = static_cast<size_t>(triCount) * 3;
            if (hasSourceUVs && sourceUVs.size() >= srcCorner + cornerCount) {
                m_blasUVs.insert(m_blasUVs.end(), sourceUVs.begin() + static_cast<std::ptrdiff_t>(srcCorner),
                                 sourceUVs.begin() + static_cast<std::ptrdiff_t>(srcCorner + cornerCount));
            } else {
                m_blasUVs.insert(m_blasUVs.end(), cornerCount, RTVec2{});
            }
            if (hasSourceNormals && sourceNormals.size() >= srcCorner + cornerCount) {
                m_blasNormals.insert(m_blasNormals.end(), sourceNormals.begin() + static_cast<std::ptrdiff_t>(srcCorner),
                                     sourceNormals.begin() + static_cast<std::ptrdiff_t>(srcCorner + cornerCount));
            } else {
                m_blasNormals.insert(m_blasNormals.end(), cornerCount, RTVec4{});
            }
            if (hasSourceTangents && sourceTangents.size() >= srcCorner + cornerCount) {
                m_blasTangents.insert(m_blasTangents.end(), sourceTangents.begin() + static_cast<std::ptrdiff_t>(srcCorner),
                                      sourceTangents.begin() + static_cast<std::ptrdiff_t>(srcCorner + cornerCount));
            } else {
                m_blasTangents.insert(m_blasTangents.end(), cornerCount, RTVec4{});
            }
            if (hasSourcePrevPositions && sourcePrevPositions.size() >= srcCorner + cornerCount) {
                m_blasPrevPositions.insert(m_blasPrevPositions.end(), sourcePrevPositions.begin() + static_cast<std::ptrdiff_t>(srcCorner),
                                           sourcePrevPositions.begin() + static_cast<std::ptrdiff_t>(srcCorner + cornerCount));
            } else if (sourceVertices.size() >= srcCorner + cornerCount) {
                m_blasPrevPositions.insert(m_blasPrevPositions.end(), sourceVertices.begin() + static_cast<std::ptrdiff_t>(srcCorner),
                                           sourceVertices.begin() + static_cast<std::ptrdiff_t>(srcCorner + cornerCount));
            } else {
                m_blasPrevPositions.insert(m_blasPrevPositions.end(), cornerCount, RTVec4{});
            }
            validPrimTotal += triCount;
        } else {
        m_blasUVs.resize(static_cast<size_t>(triOffset + triCount) * 3);
        m_blasNormals.resize(static_cast<size_t>(triOffset + triCount) * 3);
        m_blasTangents.resize(static_cast<size_t>(triOffset + triCount) * 3);
        m_blasPrevPositions.resize(static_cast<size_t>(triOffset + triCount) * 3);
        for (size_t i = 0; i < triCount; ++i) {
            const size_t localSlot = static_cast<size_t>(triOffset) + i;
            const uint32_t origPrim = BitcastU32(m_blasTriangles[localSlot * 3].w);
            const bool validOrig = origPrim < triCount;
            const size_t globalPrim = srcInst.firstTriangle + (validOrig ? origPrim : 0u);
            const uint32_t materialIndex =
                globalPrim < sourceMaterials.size() ? sourceMaterials[globalPrim] : 0u;
            if (validOrig) ++validPrimTotal;
            m_blasTriangles[localSlot * 3 + 1].w = BitcastFloat(materialIndex);

            RTVec2* dstUV = &m_blasUVs[localSlot * 3];
            if (validOrig && hasSourceUVs) {
                const RTVec2* srcUV = &sourceUVs[globalPrim * 3];
                dstUV[0] = srcUV[0];
                dstUV[1] = srcUV[1];
                dstUV[2] = srcUV[2];
            } else {
                dstUV[0] = dstUV[1] = dstUV[2] = RTVec2{};
            }

            // 角点平滑法线（世界空间）与三角形槽位一一对应，供closest-hit插值着色法线，
            // 消除平面着色的多边形网格感（对应path_tracer.cu的normals缓冲）
            RTVec4* dstN = &m_blasNormals[localSlot * 3];
            if (validOrig && hasSourceNormals) {
                const RTVec4* srcN = &sourceNormals[globalPrim * 3];
                dstN[0] = srcN[0];
                dstN[1] = srcN[1];
                dstN[2] = srcN[2];
            } else {
                dstN[0] = dstN[1] = dstN[2] = RTVec4{};
            }
            RTVec4* dstT = &m_blasTangents[localSlot * 3];
            if (validOrig && hasSourceTangents) {
                const RTVec4* srcT = &sourceTangents[globalPrim * 3];
                dstT[0] = srcT[0];
                dstT[1] = srcT[1];
                dstT[2] = srcT[2];
            } else {
                dstT[0] = dstT[1] = dstT[2] = RTVec4{};
            }
            // 上一帧角点世界坐标（与当前角点一一对应；缺失时退化为当前坐标）
            RTVec4* dstPrev = &m_blasPrevPositions[localSlot * 3];
            if (validOrig && hasSourcePrevPositions) {
                const RTVec4* srcP = &sourcePrevPositions[globalPrim * 3];
                dstPrev[0] = srcP[0];
                dstPrev[1] = srcP[1];
                dstPrev[2] = srcP[2];
            } else if (validOrig) {
                const RTVec4* srcP = &sourceVertices[globalPrim * 3];
                dstPrev[0] = srcP[0];
                dstPrev[1] = srcP[1];
                dstPrev[2] = srcP[2];
            } else {
                dstPrev[0] = dstPrev[1] = dstPrev[2] = RTVec4{};
            }
        }
        }

        RTInstance inst;
        inst.nodeOffset = nodeOffset;
        inst.triOffset = triOffset;
        inst.id = static_cast<uint32_t>(m_instances.size());
        inst.pad = 0;
        m_instances.push_back(inst);
        // 快照身份与实例一一对齐：动态物体跨快照匹配（运动向量）+历史重置策略判定
        RTInstanceSnapshot snap;
        snap.key = srcInst.modelKey;
        snap.firstTriangle = srcInst.firstTriangle;
        snap.triangleCount = triCount;
        snap.matrix = srcInst.modelMatrix;
        m_instanceSnapshots.push_back(snap);
        instanceBounds.push_back(srcInst.bounds);
    }

    if (m_instances.empty()) {
        m_ready = true;
        m_stats.buildMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        if (DEBUG_INFO_LV > 0) {
            std::cout << "[RT] 场景TLAS/BLAS: 未生成有效 BLAS 实例" << std::endl;
        }
        return;
    }

    // ----------2.在实例包围盒上构建TLAS（硬件光追模式跳过CPU节点，由GPU加速结构负责）----------
    if (!buildCpuBvh) {
        // 无需CPU节点
    } else if (m_instances.size() == 1) {
        // 着色器约定root固定为内部节点0：单实例时构造一个内部根，两个子引用都指向实例0
        const RTBounds& b = instanceBounds[0];
        const uint32_t leaf = kTLASLeafFlag; // instance 0
        RTBVHNode root;
        root.lminLeft = RTVec4(b.min.x, b.min.y, b.min.z, BitcastFloat(leaf));
        root.lmaxRight = RTVec4(b.max.x, b.max.y, b.max.z, BitcastFloat(leaf));
        root.rminTri = RTVec4(b.min.x, b.min.y, b.min.z, 0.0f);
        root.rmaxFirst = RTVec4(b.max.x, b.max.y, b.max.z, 0.0f);
        m_tlasNodes.push_back(root);
        m_stats.tlasDepth = 1;
    } else {
        std::vector<uint32_t> order(m_instances.size());
        std::iota(order.begin(), order.end(), 0u);
        TLASBuildContext ctx{m_tlasNodes, order, instanceBounds, 0};
        m_tlasNodes.reserve(m_instances.size() * 2);
        BuildTLASNode(ctx, 0, order.size(), 0);
        m_stats.tlasDepth = ctx.maxDepth;
    }

    // ----------3.硬件加速结构CPU输入缓存（展开为float3顶点；主线程不再从映射GPU缓冲回读）----------
    {
        std::shared_ptr<std::vector<float>> hwVerts;
        if (!buildCpuBvh) {
            // 直接使用逐实例缓存的展开顶点（避免再次遍历全部三角形）
            hwVerts = std::make_shared<std::vector<float>>(std::move(hwVertsAccum));
        } else {
            hwVerts = std::make_shared<std::vector<float>>();
            hwVerts->resize(m_blasTriangles.size() * 3); // 每三角形3个slot * 3坐标
            float* dst = hwVerts->data();
            const size_t triCount = m_blasTriangles.size() / 3;
            for (size_t t = 0; t < triCount; ++t) {
                const RTVec4& v0 = m_blasTriangles[t * 3 + 0];
                const RTVec4& e1 = m_blasTriangles[t * 3 + 1];
                const RTVec4& e2 = m_blasTriangles[t * 3 + 2];
                float* out = dst + t * 9;
                out[0] = v0.x; out[1] = v0.y; out[2] = v0.z;
                out[3] = v0.x + e1.x; out[4] = v0.y + e1.y; out[5] = v0.z + e1.z;
                out[6] = v0.x + e2.x; out[7] = v0.y + e2.y; out[8] = v0.z + e2.z;
            }
        }
        m_hwTriangleVertices = std::move(hwVerts);
        m_hwInstTriOffsets.resize(m_instances.size());
        m_hwInstTriCounts.resize(m_instances.size());
        for (size_t i = 0; i < m_instances.size(); ++i) {
            m_hwInstTriOffsets[i] = m_instances[i].triOffset;
            m_hwInstTriCounts[i] = static_cast<uint32_t>(m_instanceSnapshots[i].triangleCount);
        }
    }

    m_stats.instanceCount = m_instances.size();
    m_stats.tlasNodeCount = m_tlasNodes.size();
    m_stats.blasNodeCount = m_blasNodes.size();
    m_stats.blasTriangleCount = m_blasTriangles.size() / 3;
    m_stats.buildMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    m_ready = true;

    if (DEBUG_INFO_LV > 0) {
        std::cout << "[RT] 场景TLAS/BLAS(CPU/IO): 实例 " << m_stats.instanceCount
                  << (buildCpuBvh ? ", TLAS 节点 " : " (硬件光追模式，跳过CPU BVH节点), TLAS 节点 ")
                  << m_stats.tlasNodeCount
                  << " (深度 " << m_stats.tlasDepth << ")"
                  << ", BLAS 节点 " << m_stats.blasNodeCount
                  << ", 三角形 " << m_stats.blasTriangleCount
                  << ", 节点大小 " << sizeof(RTBVHNode) << " B"
                  << ", 构建 " << std::fixed << std::setprecision(1) << m_stats.buildMs << " ms"
                  << " (原始索引有效 " << validPrimTotal << "/" << m_stats.blasTriangleCount << ")"
                  << std::endl;
    }
}

} // namespace Cubewright::RT
