// include/graphics/rt_bvh.h
// 场景两级加速结构（TLAS/BLAS）：
//   - BLAS：每个模型实例一组 TinyBVH GPU 节点 + 世界空间三角形 + 角点 UV（位于合并数组的连续区间）
//   - TLAS：所有实例世界包围盒构成的 64 字节节点 BVH（与 TinyBVH GPU 节点布局一致，叶子引用低 31 位为实例索引）
// CPU 端结果由 IO 线程构建（SceneTLAS），主线程上传为 5 个 SSBO（TLASBuffer）。
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
#include "graphics/rt_scene.h"

namespace Cubewright::RT {

// 与 tinybvh::BVH_GPU<float,uint32_t>::BVHNode 内存布局一致（64 字节、16 字节对齐）。
// 即 Aila & Laine 的 GPU 友好节点格式：内部节点保存两个子节点的包围盒和子引用；
// 子引用最高位为 1 表示叶子：
//   - BLAS 节点：叶子 bit24~30 = 三角形数，bit0~23 = 三角形槽位起点；内部节点为 BLAS 内相对节点下标
//   - TLAS 节点：叶子 bit0~30 = 实例索引（单实例叶子）；内部节点为 TLAS 内相对节点下标（root 固定为 0）
struct alignas(16) RTBVHNode {
    RTVec4 lminLeft;   // xyz: 左子 AABB 最小角; w: 左子引用（uint 位模式）
    RTVec4 lmaxRight;  // xyz: 左子 AABB 最大角; w: 右子引用
    RTVec4 rminTri;    // xyz: 右子 AABB 最小角; w: 未用（TinyBVH 保留字段）
    RTVec4 rmaxFirst;  // xyz: 右子 AABB 最大角; w: 未用（TinyBVH 保留字段）
};

// 与着色器 uvec4 gInstances[] 一一对应（16 字节）。
// nodeOffset / triOffset 均为“本实例 BLAS 连续区间”在合并数组中的起始下标：
//   BLAS 节点下标直接在合并 BLAS 节点数组上使用 nodeOffset + 局部引用；
//   三角形与 UV 槽位使用 triOffset + 局部槽位（每三角形 3 个 vec4/vec2）。
struct RTInstance {
    uint32_t nodeOffset = 0;
    uint32_t triOffset = 0;
    uint32_t id = 0;     // 实例序号（对应 StaticScene::GetInstances() 下标）
    uint32_t pad = 0;
};

struct TLASStats {
    size_t instanceCount = 0;      // TLAS 实例数（有有效三角形的模型数）
    size_t tlasNodeCount = 0;      // TLAS 节点数（内部节点 + 根，叶子内联在父节点中）
    size_t tlasDepth = 0;          // TLAS 深度
    size_t blasNodeCount = 0;      // 所有 BLAS 节点总数
    size_t blasTriangleCount = 0;  // 所有 BLAS 三角形总数
    double buildMs = 0.0;
};

// 场景两级加速结构（CPU 侧结果，不依赖 TinyBVH 头文件，可安全从 IO 线程移交给主线程）。
class SceneTLAS {
public:
    SceneTLAS() = default;

    // 纯 CPU 构建：对 StaticScene 的每个实例区间用 TinyBVH 单独构建 BLAS，再在实例包围盒上构建 TLAS。
    // 不做任何 GL 操作，应在 IO 线程调用。
    void Build(const StaticScene& scene);
    void Clear();

    bool IsReady() const { return m_ready; }
    bool IsEmpty() const { return m_tlasNodes.empty() || m_instances.empty(); }

    size_t InstanceCount() const { return m_instances.size(); }
    size_t TLASNodeCount() const { return m_tlasNodes.size(); }
    size_t BLASNodeCount() const { return m_blasNodes.size(); }
    size_t TriangleCount() const { return m_blasTriangles.size() / 3; }

    const std::vector<RTBVHNode>& GetTLASNodes() const { return m_tlasNodes; }
    const std::vector<RTInstance>& GetInstances() const { return m_instances; }
    const std::vector<RTBVHNode>& GetBLASNodes() const { return m_blasNodes; }
    // 合并后的 BLAS 三角形：每三角形 3 个 RTVec4（v0 / e1 / e2），e1.w 为全局材质索引（uint 位模式）
    const std::vector<RTVec4>& GetTriangles() const { return m_blasTriangles; }
    // 与三角形槽位顺序一致的角点 UV（每三角形 3 个 RTVec2）
    const std::vector<RTVec2>& GetTriangleUVs() const { return m_blasUVs; }
    const TLASStats& GetStats() const { return m_stats; }

private:
    std::vector<RTBVHNode> m_tlasNodes;
    std::vector<RTInstance> m_instances;
    std::vector<RTBVHNode> m_blasNodes;
    std::vector<RTVec4> m_blasTriangles;
    std::vector<RTVec2> m_blasUVs;
    TLASStats m_stats;
    bool m_ready = false;
};

// GPU 侧 SSBO 容器：只能在主线程（GL 上下文当前）调用。
// 着色器绑定约定（见 Bind 默认参数）：
//   binding 0: TLAS 节点数组     vec4[nodes*4]
//   binding 1: TLAS 实例数组     uvec4[instances]（nodeOffset, triOffset, id, pad）
//   binding 2: BLAS 节点数组     vec4[blasNodes*4]
//   binding 3: BLAS 三角形数组   vec4[triangles*3]
//   binding 4: BLAS UV 数组      vec2[triangles*3]
class TLASBuffer {
public:
    TLASBuffer() = default;
    ~TLASBuffer();

    TLASBuffer(const TLASBuffer&) = delete;
    TLASBuffer& operator=(const TLASBuffer&) = delete;

    // 依据 CPU 结果创建并填充 5 个 SSBO（空结果时直接返回，IsValid()==false）
    void Upload(const SceneTLAS& tlas);
    void Release();
    void Bind(uint32_t tlasNodeBinding = 0, uint32_t instanceBinding = 1,
              uint32_t blasNodeBinding = 2, uint32_t triangleBinding = 3,
              uint32_t uvBinding = 4) const;

    bool IsValid() const {
        return m_tlasNodeSSBO != 0 && m_instanceSSBO != 0 && m_blasNodeSSBO != 0 &&
               m_triangleSSBO != 0 && m_uvSSBO != 0;
    }
    uint32_t GetTLASNodeSSBO() const { return m_tlasNodeSSBO; }
    uint32_t GetInstanceSSBO() const { return m_instanceSSBO; }
    uint32_t GetBLASNodeSSBO() const { return m_blasNodeSSBO; }
    uint32_t GetTriangleSSBO() const { return m_triangleSSBO; }
    uint32_t GetUVSSBO() const { return m_uvSSBO; }

    size_t TLASNodeCount() const { return m_tlasNodeCount; }
    size_t InstanceCount() const { return m_instanceCount; }
    size_t BLASNodeCount() const { return m_blasNodeCount; }
    size_t TriangleCount() const { return m_triangleCount; }

    size_t TLASNodeBytes() const { return m_tlasNodeCount * sizeof(RTBVHNode); }
    size_t InstanceBytes() const { return m_instanceCount * sizeof(RTInstance); }
    size_t BLASNodeBytes() const { return m_blasNodeCount * sizeof(RTBVHNode); }
    size_t TriangleBytes() const { return m_triangleCount * 3 * sizeof(RTVec4); }
    size_t UVBytes() const { return m_triangleCount * 3 * sizeof(RTVec2); }
    // 每次 Upload 递增（即使 GL buffer 名被复用，也能可靠检测场景几何快照变化）
    uint64_t GetGeneration() const { return m_generation; }

private:
    uint32_t m_tlasNodeSSBO = 0;
    uint32_t m_instanceSSBO = 0;
    uint32_t m_blasNodeSSBO = 0;
    uint32_t m_triangleSSBO = 0;
    uint32_t m_uvSSBO = 0;
    size_t m_tlasNodeCount = 0;
    size_t m_instanceCount = 0;
    size_t m_blasNodeCount = 0;
    size_t m_triangleCount = 0;
    uint64_t m_generation = 0;
};

} // namespace Cubewright::RT
