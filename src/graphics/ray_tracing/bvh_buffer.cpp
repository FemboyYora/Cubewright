// src/graphics/ray_tracing/bvh_buffer.cpp
// 主线程Vulkan侧：把IO线程构建好的TLAS/BLAS上传为5个SSBO。
#include "pch.h"
#include "graphics/ray_tracing/bvh.h"
#include "graphics/vk.h"

#include <iomanip>

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {

namespace {
// 全局单调的代际号：每个TLASBuffer实例（场景）共享同一计数器，
// 避免切换场景后新场景从1开始与旧场景代际碰撞（硬件光追加速结构/快照切换检测都依赖它唯一）。
std::atomic<uint64_t> s_nextTlasGeneration{0};

// 求模型矩阵的逆并检查有限性；奇异/退化矩阵返回false（该快照退回全屏历史重置，避免错误运动向量）
bool SafeInverse(const mat4& m, mat4& out) {
    const float det = glm::determinant(m);
    if (!std::isfinite(det) || std::fabs(det) < 1e-12f) return false;
    out = glm::inverse(m);
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            if (!std::isfinite(out[c][r])) return false;
        }
    }
    return true;
}
} // namespace

TLASBuffer::~TLASBuffer() {
    Release();
}

void TLASBuffer::ClearSnapshotTracking() {
    m_prevSnapshots.clear();
    m_transitionMotion.clear();
    m_lastTransitionRigid = false;
}

void TLASBuffer::Release() {
    auto del = [](VK::BufHandle& id) {
        if (id) {
            VK::DestroyBuffer(id);
            id = 0;
        }
    };
    del(m_tlasNodeSSBO);
    del(m_instanceSSBO);
    del(m_blasNodeSSBO);
    del(m_triangleSSBO);
    del(m_uvSSBO);
    del(m_normalSSBO);
    del(m_tangentSSBO);
    del(m_prevPosSSBO);
    m_hwVertices.reset();
    m_hwInstTriOffsets.clear();
    m_hwInstTriCounts.clear();
    m_tlasNodeCount = 0;
    m_instanceCount = 0;
    m_blasNodeCount = 0;
    m_triangleCount = 0;
}

void TLASBuffer::Upload(const GeometryTLAS& tlas) {
    // ----------0.快照切换分析：与上一次上传的实例快照逐项匹配（动态物体运动向量+历史重置策略）----------
    // 实例集合、顺序与几何区间全部一致→纯刚体变换：每个实例记录prevFromCur=M_prev*inverse(M_cur)；
    // 否则（首次/增删实例/几何或材质重建）→刚体标志为false，所有矩阵退回单位阵，路径追踪侧做全屏历史重置。
    {
        const std::vector<RTInstanceSnapshot>& snaps = tlas.GetInstanceSnapshots();
        const size_t n = snaps.size();
        bool rigid = !m_prevSnapshots.empty() && n > 0 && m_prevSnapshots.size() == n;
        if (rigid) {
            for (size_t i = 0; i < n; ++i) {
                const RTInstanceSnapshot& a = m_prevSnapshots[i];
                const RTInstanceSnapshot& b = snaps[i];
                if (a.key != b.key || a.firstTriangle != b.firstTriangle ||
                    a.triangleCount != b.triangleCount) {
                    rigid = false;
                    break;
                }
            }
        }
        m_transitionMotion.assign(n, mat4(1.0f));
        if (rigid) {
            for (size_t i = 0; i < n; ++i) {
                mat4 inv{1.0f};
                if (!SafeInverse(snaps[i].matrix, inv)) {
                    rigid = false;
                    break;
                }
                m_transitionMotion[i] = m_prevSnapshots[i].matrix * inv;
            }
        }
        if (!rigid) m_transitionMotion.assign(n, mat4(1.0f));
        m_lastTransitionRigid = rigid;
        m_prevSnapshots = snaps;
    }

    // 即使本次为空也取新代际，确保任何上传事件都能被观察者识别为新的快照
    m_generation = s_nextTlasGeneration.fetch_add(1, std::memory_order_relaxed) + 1;
    if (tlas.IsEmpty()) {
        Release();
        return;
    }
    if (!VK::IsReady()) return;

    const auto start = std::chrono::steady_clock::now();

    // 缓冲复用：尺寸足够的旧缓冲直接原地更新（避免动画每帧创建/销毁8个VK缓冲）；
    // 尺寸不足或首次时重建。
    auto upload = [](VK::BufHandle& id, const void* data, size_t bytes) {
        if (bytes == 0 || data == nullptr) return;
        if (id && VK::GetBufferSize(id) >= bytes) {
            VK::UpdateBuffer(id, data, bytes);
            return;
        }
        if (id) VK::DestroyBuffer(id);
        id = VK::CreateStorageBuffer(data, bytes);
    };

    // binding0:TLAS节点（64字节Aila&Laine节点）；硬件光追模式下无CPU节点，写入占位节点保持描述符有效
    const std::vector<RTBVHNode>& tlasNodes = tlas.GetTLASNodes();
    if (!tlasNodes.empty()) {
        upload(m_tlasNodeSSBO, tlasNodes.data(), tlasNodes.size() * sizeof(RTBVHNode));
    } else {
        const RTBVHNode placeholder{};
        upload(m_tlasNodeSSBO, &placeholder, sizeof(placeholder));
    }

    // binding1:实例表（uvec4：nodeOffset,triOffset,id,pad）
    const std::vector<RTInstance>& instances = tlas.GetInstances();
    upload(m_instanceSSBO, instances.data(), instances.size() * sizeof(RTInstance));

    // binding2:BLAS节点（硬件光追模式无CPU节点时同上使用占位节点）
    const std::vector<RTBVHNode>& blasNodes = tlas.GetBLASNodes();
    if (!blasNodes.empty()) {
        upload(m_blasNodeSSBO, blasNodes.data(), blasNodes.size() * sizeof(RTBVHNode));
    } else {
        const RTBVHNode placeholder{};
        upload(m_blasNodeSSBO, &placeholder, sizeof(placeholder));
    }

    // binding3:BLAS三角形（每三角形3个RTVec4：v0/e1/e2）
    const std::vector<RTVec4>& triangles = tlas.GetTriangles();
    upload(m_triangleSSBO, triangles.data(), triangles.size() * sizeof(RTVec4));

    // binding4:BLAS角点UV（每三角形3个RTVec2）
    const std::vector<RTVec2>& uvs = tlas.GetTriangleUVs();
    upload(m_uvSSBO, uvs.data(), uvs.size() * sizeof(RTVec2));

    // 路径追踪binding12:BLAS角点平滑法线（每三角形3个RTVec4；无数据时保持已分配的0字节缓冲）
    // 注意：Upload()中对bytes==0直接跳过创建，因此即使场景无平滑法线也要保证SSBO有效
    const std::vector<RTVec4>& normals = tlas.GetTriangleNormals();
    if (!normals.empty()) {
        upload(m_normalSSBO, normals.data(), normals.size() * sizeof(RTVec4));
    } else {
        const RTVec4 zero[3] = {};
        upload(m_normalSSBO, zero, sizeof(zero));
    }
    // 路径追踪binding28:BLAS角点切线（法线贴图TBN）
    const std::vector<RTVec4>& tangents = tlas.GetTriangleTangents();
    if (!tangents.empty()) {
        upload(m_tangentSSBO, tangents.data(), tangents.size() * sizeof(RTVec4));
    } else {
        const RTVec4 zero[3] = {};
        upload(m_tangentSSBO, zero, sizeof(zero));
    }
    // 路径追踪binding29:BLAS角点上一帧世界坐标（逐顶点运动向量，支持蒙皮/morph/刚体）
    const std::vector<RTVec4>& prevPos = tlas.GetTrianglePrevPositions();
    if (!prevPos.empty()) {
        upload(m_prevPosSSBO, prevPos.data(), prevPos.size() * sizeof(RTVec4));
    } else {
        const RTVec4 zero[3] = {};
        upload(m_prevPosSSBO, zero, sizeof(zero));
    }

    m_tlasNodeCount = tlasNodes.size();
    m_instanceCount = instances.size();
    m_blasNodeCount = blasNodes.size();
    m_triangleCount = triangles.size() / 3;
    m_hwVertices = tlas.GetHwTriangleVertices();
    m_hwInstTriOffsets = tlas.GetHwInstanceTriOffsets();
    m_hwInstTriCounts = tlas.GetHwInstanceTriCounts();

    if (DEBUG_INFO_LV > 0) {
        const double uploadMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        const double tlasMB = static_cast<double>(TLASNodeBytes()) / (1024.0 * 1024.0);
        const double instKB = static_cast<double>(InstanceBytes()) / 1024.0;
        const double blasMB = static_cast<double>(BLASNodeBytes()) / (1024.0 * 1024.0);
        const double triMB = static_cast<double>(TriangleBytes()) / (1024.0 * 1024.0);
        const double uvMB = static_cast<double>(UVBytes()) / (1024.0 * 1024.0);
        const double nrmMB = static_cast<double>(NormalBytes()) / (1024.0 * 1024.0);
        std::cout << "[RT] 场景TLAS/BLAS(GPU上传): 实例 " << m_instanceCount
                  << " (" << std::fixed << std::setprecision(1) << instKB << " KB)"
                  << ", TLAS 节点 SSBO " << std::setprecision(2) << tlasMB << " MB (" << m_tlasNodeCount << " 节点)"
                  << ", BLAS 节点 SSBO " << blasMB << " MB (" << m_blasNodeCount << " 节点)"
                  << ", 三角形 SSBO " << triMB << " MB (" << m_triangleCount << " 三角形)"
                  << ", UV SSBO " << uvMB << " MB"
                  << ", 法线 SSBO " << nrmMB << " MB"
                  << ", 上传耗时 " << uploadMs << " ms"
                  << std::endl;
    }
}

void TLASBuffer::BindToSet(VkDescriptorSet set, uint32_t baseBinding) const {
    if (!IsValid() || set == VK_NULL_HANDLE) return;
    if (m_tlasNodeSSBO) VK::UpdateStorageBuffer(set, baseBinding + 0, m_tlasNodeSSBO);
    if (m_instanceSSBO) VK::UpdateStorageBuffer(set, baseBinding + 1, m_instanceSSBO);
    if (m_blasNodeSSBO) VK::UpdateStorageBuffer(set, baseBinding + 2, m_blasNodeSSBO);
    if (m_triangleSSBO) VK::UpdateStorageBuffer(set, baseBinding + 3, m_triangleSSBO);
    if (m_uvSSBO) VK::UpdateStorageBuffer(set, baseBinding + 4, m_uvSSBO);
}

} // namespace Cubewright::RT
