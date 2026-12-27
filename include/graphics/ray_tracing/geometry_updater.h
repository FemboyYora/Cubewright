// include/graphics/ray_tracing/geometry_updater.h
// 当前场景的光追几何同步器：持有世界空间几何快照（GeometrySnapshot）、CPU侧TLAS/BLAS
// （SceneTLAS）与GPU缓冲（TLASBuffer）；检测模型/变换/材质变化后在IO线程后台重建，
// 主线程接管并上传。场景本身不关心重建细节，只通过本类读写光追几何。
#pragma once
#include <cstdint>
#include "graphics/ray_tracing/geometry_snapshot.h"
#include "graphics/ray_tracing/bvh.h"

namespace Cubewright::RT {

// 后台重建任务（定义于geometry_updater.cpp；IO线程写入CPU结果，主线程接管）
struct GeometryRebuildJob;

class GeometryUpdater {
public:
    GeometryUpdater() = default;
    ~GeometryUpdater();

    GeometryUpdater(const GeometryUpdater&) = delete;
    GeometryUpdater& operator=(const GeometryUpdater&) = delete;

    // 阻塞入口（主线程）：用当前ModelRegistry重建几何快照+BVH并上传
    void BuildBlocking();
    // 接管IO线程构建好的CPU结果（纯数据移交，不触碰GPU）
    void Install(GeometrySnapshot&& geometry, SceneTLAS&& tlas);
    // 把已安装的TLAS/BLAS上传为GPU缓冲，并记录当前场景签名
    bool Upload();

    // 每帧主线程调用：接管已完成的后台任务；签名变化稳定后发起新的IO重建
    void Update(bool immediate = false);
    // 加载收尾：跳过防抖推进重建；返回快照是否已与当前场景同步
    bool TickForLoad();
    // 是否有后台重建任务正在读取模型几何（删除模型前检查）
    bool HasInFlight() const;
    // 等待在途任务结束并丢弃结果（删除模型/退出前调用，避免IO线程读取已释放几何）
    void WaitPending();
    // 等待在途任务并释放GPU缓冲与CPU快照（场景清理用）
    void Reset();

    bool IsReady() const { return m_buffer.IsValid(); }
    // 几何快照是否已与当前场景完全同步（无在途重建、当前快照签名等于最新观察签名）
    bool IsSyncedToScene() const {
        return m_hasSignature && !m_job && m_observedSignature == m_sceneSignature;
    }
    const GeometrySnapshot& Geometry() const { return m_geometry; }
    const TLASBuffer& GpuBuffer() const { return m_buffer; }

private:
    GeometrySnapshot m_geometry;
    SceneTLAS m_tlas;
    TLASBuffer m_buffer;

    // 当前快照签名vs最近观察到的场景签名（模型列表/矩阵/网格/材质）
    bool m_hasSignature = false;
    uint64_t m_sceneSignature = 0;
    uint64_t m_observedSignature = 0;
    std::chrono::steady_clock::time_point m_observedChangeTime{};
    std::shared_ptr<GeometryRebuildJob> m_job;
    unsigned int m_dynamicUpdateCount = 0;
};

} // namespace Cubewright::RT
