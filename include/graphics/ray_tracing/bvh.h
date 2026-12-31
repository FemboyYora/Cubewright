// include/graphics/ray_tracing/bvh.h
// 场景两级加速结构（TLAS/BLAS）：
//   -BLAS：每个模型实例一组TinyBVH GPU节点+世界空间三角形+角点UV+角点平滑法线
//     （位于合并数组的连续区间）
//   -TLAS：所有实例世界包围盒构成的64字节节点BVH（与TinyBVH GPU节点布局一致，叶子引用低31位为实例索引）
// CPU端结果由IO线程构建（GeometryTLAS），主线程上传为6个SSBO（TLASBuffer）。
#pragma once
#include <cstddef>
#include <cstdint>
#include "graphics/ray_tracing/geometry_snapshot.h"
#include "graphics/vk.h"

namespace Cubewright::RT {

// 与tinybvh::BVH_GPU<float,uint32_t>::BVHNode内存布局一致（64字节、16字节对齐）。
// 即Aila&Laine的GPU友好节点格式：内部节点保存两个子节点的包围盒和子引用；
// 子引用最高位为1表示叶子：
//   -BLAS节点：叶子bit24~30=三角形数，bit0~23=三角形槽位起点；内部节点为BLAS内相对节点下标
//   -TLAS节点：叶子bit0~30=实例索引（单实例叶子）；内部节点为TLAS内相对节点下标（root固定为0）
struct alignas(16) RTBVHNode {
    RTVec4 lminLeft;   // xyz:左子AABB最小角;w:左子引用（uint位模式）
    RTVec4 lmaxRight;  // xyz:左子AABB最大角;w:右子引用
    RTVec4 rminTri;    // xyz:右子AABB最小角;w:未用（TinyBVH保留字段）
    RTVec4 rmaxFirst;  // xyz:右子AABB最大角;w:未用（TinyBVH保留字段）
};

// 与着色器uvec4gInstances[]一一对应（16字节）。
// nodeOffset/triOffset均为“本实例BLAS连续区间”在合并数组中的起始下标：
//   BLAS节点下标直接在合并BLAS节点数组上使用nodeOffset+局部引用；
//   三角形与UV槽位使用triOffset+局部槽位（每三角形3个vec4/vec2）。
struct RTInstance {
    uint32_t nodeOffset = 0;
    uint32_t triOffset = 0;
    uint32_t id = 0;     // 实例序号（对应GeometrySnapshot::GetInstances()下标）
    uint32_t pad = 0;
};

struct TLASStats {
    size_t instanceCount = 0;      // TLAS实例数（有有效三角形的模型数）
    size_t tlasNodeCount = 0;      // TLAS节点数（内部节点+根，叶子内联在父节点中）
    size_t tlasDepth = 0;          // TLAS深度
    size_t blasNodeCount = 0;      // 所有BLAS节点总数
    size_t blasTriangleCount = 0;  // 所有BLAS三角形总数
    double buildMs = 0.0;
};

// 每个TLAS实例的快照身份：用于相邻快照间匹配“同一实例的刚体运动”。
// 与GeometryTLAS::m_instances一一对齐（下标=着色器命中的实例号）。
struct RTInstanceSnapshot {
    const void* key = nullptr;      // 模型标识（Model指针）
    size_t firstTriangle = 0;       // 本实例在场景三角形表中的起始三角形
    size_t triangleCount = 0;       // 本实例三角形数
    mat4 matrix{1.0f};              // 构建本快照时的模型矩阵（世界=matrix*local）
};

// 场景两级加速结构（CPU侧结果，不依赖TinyBVH头文件，可安全从IO线程移交给主线程）。
class GeometryTLAS {
public:
    GeometryTLAS() = default;

    // 纯CPU构建：对GeometrySnapshot的每个实例区间构建BLAS，再在实例包围盒上构建TLAS。
    // buildCpuBvh=true：用TinyBVH为每个实例构建软件遍历节点（软件光追/回退用）。
    // buildCpuBvh=false：仅整理实例/三角形/UV/法线/切线/上一帧位置数据（硬件光追时着色器只读这些SSBO，
    //   BLAS/TLAS节点由GPU加速结构负责），跳过TinyBVH以显著降低动画每帧的CPU构建开销。
    // 不做任何GL操作，应在IO线程调用。
    void Build(const GeometrySnapshot& geometry, bool buildCpuBvh = true);
    void Clear();

    bool IsReady() const { return m_ready; }
    // 硬件光追模式不构建CPU TLAS节点（m_tlasNodes为空），因此判空不能依赖节点数组
    bool IsEmpty() const { return m_instances.empty() || m_blasTriangles.empty(); }

    size_t InstanceCount() const { return m_instances.size(); }
    size_t TLASNodeCount() const { return m_tlasNodes.size(); }
    size_t BLASNodeCount() const { return m_blasNodes.size(); }
    size_t TriangleCount() const { return m_blasTriangles.size() / 3; }

    const std::vector<RTBVHNode>& GetTLASNodes() const { return m_tlasNodes; }
    const std::vector<RTInstance>& GetInstances() const { return m_instances; }
    const std::vector<RTBVHNode>& GetBLASNodes() const { return m_blasNodes; }
    // 合并后的BLAS三角形：每三角形3个RTVec4（v0/e1/e2），e1.w为全局材质索引（uint位模式）
    const std::vector<RTVec4>& GetTriangles() const { return m_blasTriangles; }
    // 与三角形槽位顺序一致的角点UV（每三角形3个RTVec2）
    const std::vector<RTVec2>& GetTriangleUVs() const { return m_blasUVs; }
    // 与三角形槽位顺序一致的角点平滑法线（每三角形3个RTVec4，xyz=世界空间顶点法线，w=0）
    // 供路径追踪closest-hit插值着色法线（对应path_tracer.cu的normals缓冲）
    const std::vector<RTVec4>& GetTriangleNormals() const { return m_blasNormals; }
    // 与三角形槽位顺序一致的角点切线（每三角形3个RTVec4，xyz=世界空间切线，供法线贴图TBN）
    const std::vector<RTVec4>& GetTriangleTangents() const { return m_blasTangents; }
    // 与三角形槽位顺序一致的上一帧角点世界坐标（每三角形3个RTVec4，逐顶点运动向量）
    const std::vector<RTVec4>& GetTrianglePrevPositions() const { return m_blasPrevPositions; }
    // 每个实例的快照身份（与GetInstances()对齐）：动态物体运动向量与历史重置策略用
    const std::vector<RTInstanceSnapshot>& GetInstanceSnapshots() const { return m_instanceSnapshots; }
    // 硬件加速结构CPU侧输入（避免主线程从映射GPU缓冲回读慢速内存）：
    //   m_hwTriangleVertices：与m_blasTriangles槽位一致的展开顶点（每三角形9个float：v0,v1,v2）
    //   m_hwInstTriOffsets/Counts：与TLAS实例号对齐的三角形槽位区间
    std::shared_ptr<const std::vector<float>> GetHwTriangleVertices() const { return m_hwTriangleVertices; }
    const std::vector<uint32_t>& GetHwInstanceTriOffsets() const { return m_hwInstTriOffsets; }
    const std::vector<uint32_t>& GetHwInstanceTriCounts() const { return m_hwInstTriCounts; }
    const TLASStats& GetStats() const { return m_stats; }

private:
    std::vector<RTBVHNode> m_tlasNodes;
    std::vector<RTInstance> m_instances;
    std::vector<RTInstanceSnapshot> m_instanceSnapshots;
    std::vector<RTBVHNode> m_blasNodes;
    std::vector<RTVec4> m_blasTriangles;
    std::vector<RTVec2> m_blasUVs;
    std::vector<RTVec4> m_blasNormals;
    std::vector<RTVec4> m_blasTangents;
    std::vector<RTVec4> m_blasPrevPositions;
    std::shared_ptr<const std::vector<float>> m_hwTriangleVertices;
    std::vector<uint32_t> m_hwInstTriOffsets;
    std::vector<uint32_t> m_hwInstTriCounts;
    TLASStats m_stats;
    bool m_ready = false;
};

// GPU侧SSBO容器（Vulkan存储缓冲）：只能在主线程调用。
// 着色器绑定约定（BindToSet默认基址）：
//   binding0:TLAS节点数组vec4[nodes*4]
//   binding1:TLAS实例数组uvec4[instances]（nodeOffset,triOffset,id,pad）
//   binding2:BLAS节点数组vec4[blasNodes*4]
//   binding3:BLAS三角形数组vec4[triangles*3]
//   binding4:BLAS UV数组vec2[triangles*3]
//   （BLAS平滑法线SSBO单独通过GetNormalSSBO()绑定，不占用连续基址：路径追踪set binding14；
//     动态实例运动矩阵由PathTracer按TLASBuffer::GetTransitionMotion()逐帧上传，绑定binding18）
class TLASBuffer {
public:
    TLASBuffer() = default;
    ~TLASBuffer();

    TLASBuffer(const TLASBuffer&) = delete;
    TLASBuffer& operator=(const TLASBuffer&) = delete;

    // 依据CPU结果创建并填充5个SSBO（空结果时直接返回，IsValid()==false）
    void Upload(const GeometryTLAS& tlas);
    void Release();
    // 将5个SSBO一次性写入给定计算描述符集（binding base+0..4）
    void BindToSet(VkDescriptorSet set, uint32_t baseBinding = 0) const;

    bool IsValid() const {
        return m_tlasNodeSSBO != 0 && m_instanceSSBO != 0 && m_blasNodeSSBO != 0 &&
               m_triangleSSBO != 0 && m_uvSSBO != 0 && m_normalSSBO != 0 && m_tangentSSBO != 0 &&
               m_prevPosSSBO != 0;
    }
    VK::BufHandle GetTLASNodeSSBO() const { return m_tlasNodeSSBO; }
    VK::BufHandle GetInstanceSSBO() const { return m_instanceSSBO; }
    VK::BufHandle GetBLASNodeSSBO() const { return m_blasNodeSSBO; }
    VK::BufHandle GetTriangleSSBO() const { return m_triangleSSBO; }
    VK::BufHandle GetUVSSBO() const { return m_uvSSBO; }
    VK::BufHandle GetNormalSSBO() const { return m_normalSSBO; }
    VK::BufHandle GetTangentSSBO() const { return m_tangentSSBO; }
    VK::BufHandle GetPrevPositionSSBO() const { return m_prevPosSSBO; }

    size_t TLASNodeCount() const { return m_tlasNodeCount; }
    size_t InstanceCount() const { return m_instanceCount; }
    size_t BLASNodeCount() const { return m_blasNodeCount; }
    size_t TriangleCount() const { return m_triangleCount; }

    size_t TLASNodeBytes() const { return m_tlasNodeCount * sizeof(RTBVHNode); }
    size_t InstanceBytes() const { return m_instanceCount * sizeof(RTInstance); }
    size_t BLASNodeBytes() const { return m_blasNodeCount * sizeof(RTBVHNode); }
    size_t TriangleBytes() const { return m_triangleCount * 3 * sizeof(RTVec4); }
    size_t UVBytes() const { return m_triangleCount * 3 * sizeof(RTVec2); }
    size_t NormalBytes() const { return m_triangleCount * 3 * sizeof(RTVec4); }
    // 每次Upload递增（即使缓冲句柄被复用，也能可靠检测场景几何快照变化）
    uint64_t GetGeneration() const { return m_generation; }

    // ----------------动态实例运动/快照切换（任务6）----------------
    // 本次Upload相对“上一次Upload的快照”的实例对应关系：
    //   -IsLastTransitionRigid()==true：实例集合、顺序与几何区间完全一致，仅模型矩阵变化（纯刚体平移/旋转/缩放）。
    //     此时GetTransitionMotion()[i]=M_prev*inverse(M_cur)（列主序mat4），着色器用它把当前命中点
    //     还原到上一帧世界坐标；NRD可依靠运动向量重投影，无需全屏重启历史。
    //   -false：首次快照或实例增删/重排/几何变化→路径追踪应重置NRD历史；
    //     GetTransitionMotion()全为单位阵（新实例可另行用哨兵矩阵做像素级失效）。
    // 场景加载（整场景替换）前应调用ClearSnapshotTracking()，使加载后的首快照必为false。
    bool IsLastTransitionRigid() const { return m_lastTransitionRigid; }
    const std::vector<mat4>& GetTransitionMotion() const { return m_transitionMotion; }
    void ClearSnapshotTracking();
    // 本次上传快照的实例身份（与GetInstanceSSBO中实例顺序对齐），硬件光追构建BLAS时取各实例三角形数
    const std::vector<RTInstanceSnapshot>& GetInstanceSnapshots() const { return m_prevSnapshots; }
    // 硬件加速结构构建/refit的CPU侧输入（由IO线程在GeometryTLAS中预先展开，避免从映射GPU缓冲读取）
    const std::vector<float>& GetHardwareTriangleVertices() const {
        return m_hwVertices ? *m_hwVertices : m_emptyVerts;
    }
    const std::vector<uint32_t>& GetHardwareInstanceTriOffsets() const { return m_hwInstTriOffsets; }
    const std::vector<uint32_t>& GetHardwareInstanceTriCounts() const { return m_hwInstTriCounts; }

private:
    VK::BufHandle m_tlasNodeSSBO = 0;
    VK::BufHandle m_instanceSSBO = 0;
    VK::BufHandle m_blasNodeSSBO = 0;
    VK::BufHandle m_triangleSSBO = 0;
    VK::BufHandle m_uvSSBO = 0;
    VK::BufHandle m_normalSSBO = 0;
    VK::BufHandle m_tangentSSBO = 0;
    VK::BufHandle m_prevPosSSBO = 0;
    size_t m_tlasNodeCount = 0;
    size_t m_instanceCount = 0;
    size_t m_blasNodeCount = 0;
    size_t m_triangleCount = 0;
    uint64_t m_generation = 0;
    std::vector<RTInstanceSnapshot> m_prevSnapshots; // 上一次Upload的实例快照身份（随TLASBuffer生命周期）
    std::vector<mat4> m_transitionMotion;            // 本次快照每个实例的prevFromCur矩阵
    std::shared_ptr<const std::vector<float>> m_hwVertices;
    std::vector<uint32_t> m_hwInstTriOffsets;
    std::vector<uint32_t> m_hwInstTriCounts;
    std::vector<float> m_emptyVerts;
    bool m_lastTransitionRigid = false;
};

} // namespace Cubewright::RT
