// src/graphics/ray_tracing/geometry_updater.cpp
// 场景光追几何同步：通过场景签名检测模型/变换/材质变化，在IO线程防抖重建几何快照与TLAS/BLAS，并由主线程上传GPU缓冲。
#include "pch.h"
#include "graphics/ray_tracing/geometry_updater.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include "resources/material.h"
#include "resources/texture.h"
#include "loaders/resource.h"
#include "graphics/ray_tracing/path_tracer.h"

#include <iomanip>

namespace Cubewright {
extern bool RT_INTERACTIVE_EDIT;
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {

// 后台重建任务：IO线程写CPU结果，主线程轮询done后接管并上传
struct GeometryRebuildJob {
    GeometrySnapshot geometry;
    GeometryTLAS tlas;
    std::atomic<bool> done{false};
    bool ok = false;
    bool cancelled = false;
    bool buildCpuBvh = true;
    std::shared_ptr<const GeometrySnapshotCache> geoCache;
    uint64_t signature = 0;
    double geometryMs = 0.0;
    double tlasMs = 0.0;
    std::chrono::steady_clock::time_point started{};
};

namespace {
using RL = Loaders::Resource;
using Clock = std::chrono::steady_clock;

// 连续变换防抖：拖动模型时等签名稳定100ms后再投递IO重建，避免每帧重复构建
constexpr auto kDynamicDebounce = std::chrono::milliseconds(100);

uint64_t HashBytes(uint64_t hash, const void* data, size_t bytes) {
    const auto* p = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < bytes; ++i) {
        hash ^= static_cast<uint64_t>(p[i]);
        hash *= 1099511628211ull;
    }
    return hash;
}

// 场景签名：模型列表（指针/顺序）+各模型矩阵+网格数据地址/规模+材质/纹理版本；任一变化即需重建快照
uint64_t ComputeGeometrySignature() {
    uint64_t hash = 1469598103934665603ull;
    const size_t count = ModelRegistry::All().size();
    hash = HashBytes(hash, &count, sizeof(count));
    for (::Cubewright::Model* model : ModelRegistry::All()) {
        const uintptr_t ptr = reinterpret_cast<uintptr_t>(model);
        hash = HashBytes(hash, &ptr, sizeof(ptr));
        if (!model) continue;
        const bool visible = model->IsVisible();
        hash = HashBytes(hash, &visible, sizeof(visible));
        const uint64_t visualRev = model->GetVisualRevision();
        hash = HashBytes(hash, &visualRev, sizeof(visualRev));
        const mat4& m = model->GetModelMatrix();
        hash = HashBytes(hash, &m, sizeof(m));
        const uint64_t animVersion = model->GetAnimationVersion();
        hash = HashBytes(hash, &animVersion, sizeof(animVersion));
        const auto& meshes = model->GetMeshes();
        const size_t meshCount = meshes.size();
        hash = HashBytes(hash, &meshCount, sizeof(meshCount));
        for (const Mesh& mesh : meshes) {
            const size_t vertexCount = mesh.Vertices.size();
            const size_t indexCount = mesh.GetIndices().size();
            hash = HashBytes(hash, &vertexCount, sizeof(vertexCount));
            hash = HashBytes(hash, &indexCount, sizeof(indexCount));
            const void* vertexData = static_cast<const void*>(mesh.Vertices.data());
            const void* indexData = static_cast<const void*>(mesh.GetIndices().data());
            hash = HashBytes(hash, &vertexData, sizeof(vertexData));
            hash = HashBytes(hash, &indexData, sizeof(indexData));
            // 材质字段与纹理内容（预制体基础颜色/自发光等编辑）变化也需重建光追快照，
            // 否则路径追踪读取的RTMaterial副本与纹理数组仍是旧值。
            if (const MaterialPtr& mat = mesh.GetMaterial()) {
                hash = HashBytes(hash, &mat->baseColor, sizeof(mat->baseColor));
                hash = HashBytes(hash, &mat->specular, sizeof(mat->specular));
                hash = HashBytes(hash, &mat->emission, sizeof(mat->emission));
                hash = HashBytes(hash, &mat->roughness, sizeof(mat->roughness));
                hash = HashBytes(hash, &mat->metallic, sizeof(mat->metallic));
                hash = HashBytes(hash, &mat->opacity, sizeof(mat->opacity));
                hash = HashBytes(hash, &mat->transmission, sizeof(mat->transmission));
                hash = HashBytes(hash, &mat->ior, sizeof(mat->ior));
                hash = HashBytes(hash, &mat->sheen, sizeof(mat->sheen));
                hash = HashBytes(hash, &mat->sheenRoughness, sizeof(mat->sheenRoughness));
                hash = HashBytes(hash, &mat->clearcoat, sizeof(mat->clearcoat));
                hash = HashBytes(hash, &mat->clearcoatRoughness, sizeof(mat->clearcoatRoughness));
                hash = HashBytes(hash, &mat->anisotropy, sizeof(mat->anisotropy));
                hash = HashBytes(hash, &mat->anisotropyRotation, sizeof(mat->anisotropyRotation));
                hash = HashBytes(hash, &mat->fur, sizeof(mat->fur));
                const bool tintOverride = mat->baseColorOverride;
                hash = HashBytes(hash, &tintOverride, sizeof(tintOverride));
            }
            for (const TexturePtr& tex : mesh.m_textures) {
                const uint64_t texId = tex ? static_cast<uint64_t>(tex->ID.load()) : 0;
                const uint64_t texVer = tex ? static_cast<uint64_t>(tex->ContentVersion.load()) : 0;
                hash = HashBytes(hash, &texId, sizeof(texId));
                hash = HashBytes(hash, &texVer, sizeof(texVer));
            }
        }
    }
    return hash;
}
// 可见性/材质覆盖修订号：这些变化需要即时生效（跳过防抖），且不依赖动画连续模式
uint64_t ComputeVisualRevision() {
    uint64_t hash = 1469598103934665603ull;
    for (::Cubewright::Model* model : ModelRegistry::All()) {
        const uintptr_t ptr = reinterpret_cast<uintptr_t>(model);
        hash = HashBytes(hash, &ptr, sizeof(ptr));
        if (!model) continue;
        const uint64_t rev = model->GetVisualRevision();
        hash = HashBytes(hash, &rev, sizeof(rev));
    }
    return hash;
}
} // namespace

GeometryUpdater::~GeometryUpdater() {
    WaitPending();
}

// 阻塞入口：整理场景几何，构建TLAS/BLAS并上传GPU缓冲（全部在主线程）
void GeometryUpdater::BuildBlocking() {
    m_buffer.Release();
    std::shared_ptr<const GeometrySnapshotCache> geoCache;
    m_geometry.Build(ModelRegistry::All(), nullptr, nullptr, nullptr, &geoCache);
    m_geoCache = std::move(geoCache);
    // 硬件光追可用时不需要CPU TinyBVH节点（节省动画每帧的CPU构建时间）
    const bool buildCpuBvh = !PathTracer::HardwareAccelerationUsable();
    m_tlas.Build(m_geometry, buildCpuBvh);
    m_builtCpuBvh = buildCpuBvh;
    Upload();
}

// 接管IO线程完成的CPU结果（主线程调用，纯数据移交，不触碰GPU）
void GeometryUpdater::Install(GeometrySnapshot&& geometry, GeometryTLAS&& tlas) {
    m_geometry = std::move(geometry);
    m_tlas = std::move(tlas);
}

// 把TLAS/BLAS上传到SSBO（主线程调用，GPU上下文必须可用），并记录当前场景签名
bool GeometryUpdater::Upload() {
    // 整场景加载：清空上一快照追踪，使加载后的首快照必为“非刚性切换”（路径追踪全屏重置历史）
    m_buffer.ClearSnapshotTracking();
    m_buffer.Upload(m_tlas);
    // 新场景几何/材质就绪：通知路径追踪器清空HDR累积重新采样
    if (m_buffer.IsValid()) PathTracer::RequestReset();
    const auto now = Clock::now();
    const uint64_t sig = ComputeGeometrySignature();
    m_geometrySignature = sig;
    m_observedSignature = sig;
    m_observedChangeTime = now;
    m_visualRevision = ComputeVisualRevision();
    m_hasSignature = true;
    return m_buffer.IsValid();
}

bool GeometryUpdater::HasInFlight() const {
    return m_job && !m_job->done.load(std::memory_order_acquire);
}

bool GeometryUpdater::TickForLoad() {
    if (!m_hasSignature) return true;
    Update(true);
    // 完成一次安装后若无在途任务且签名一致，则当前GPU快照已与场景同步
    return !m_job && m_observedSignature == m_geometrySignature;
}

// 每帧主线程调用：完成在途动态重建任务，或在签名变化稳定后发起新任务
void GeometryUpdater::Update(bool immediate, bool continuous) {
    if (!m_hasSignature) return; // 首次场景加载尚未完成（由加载状态机安装并上传快照）
    m_continuous = continuous;
    const auto now = Clock::now();
    const uint64_t sig = ComputeGeometrySignature();
    const uint64_t visualRev = ComputeVisualRevision();
    const bool visualChanged = (visualRev != m_visualRevision);
    m_visualRevision = visualRev;

    // 记录最近一次变化时间（用于防抖）；可见性/材质覆盖变化跳过防抖立即重建
    if (sig != m_observedSignature) {
        m_observedSignature = sig;
        m_observedChangeTime = visualChanged ? (now - kDynamicDebounce) : now;
    }
    // 硬件光追/软件BVH模式切换：CPU节点需求变化，强制重建快照（即使场景签名未变）
    const bool buildCpuBvh = !PathTracer::HardwareAccelerationUsable();
    if (buildCpuBvh != m_builtCpuBvh && !m_job) {
        m_observedSignature = sig;
        m_geometrySignature = ~sig;
        m_observedChangeTime = now;
    }

    // ----------1.完成在途任务：安装新快照、上传SSBO、重置累积----------
    if (m_job && m_job->done.load(std::memory_order_acquire)) {
        auto job = m_job;
        m_job.reset();
        // 动画连续更新时接受稍旧一帧的结果（否则每帧签名都变化会导致结果永远被丢弃）；
        // 非动画场景中若构建期间场景又变化（如刚卸载/导入模型），仍丢弃过期结果避免上传旧状态。
        const bool staleAllowed = m_continuous;
        if (job->ok && !job->cancelled && m_observedSignature != job->signature && !staleAllowed) {
            if (DEBUG_INFO_LV > 0) {
                std::cout << "[RT] 场景几何重建完成但签名已过期，丢弃结果并重建" << std::endl;
            }
        } else if (job->ok && !job->cancelled) {
            const auto uploadStart = Clock::now();
            m_geometry = std::move(job->geometry);
            m_tlas = std::move(job->tlas);
            m_geoCache = std::move(job->geoCache);
            // 不在此处显式RequestReset：PathTracer通过TLAS代际变化自行判定——
            // 仅实例刚体变换（拖动/旋转/缩放）时保留NRD历史并用实例级运动向量重投影；
            // 实例增删/几何拓扑变化时才全屏重置累积与历史。
            m_buffer.Upload(m_tlas);
            const double uploadMs = std::chrono::duration<double, std::milli>(
                Clock::now() - uploadStart).count();
            // 快照对应的是任务捕获时的签名；若期间又有变化，下一帧会继续触发重建
            m_geometrySignature = job->signature;
            m_builtCpuBvh = job->buildCpuBvh;
            ++m_dynamicUpdateCount;
            if (DEBUG_INFO_LV > 0 && (!m_continuous || (m_dynamicUpdateCount % 30u) == 0u)) {
                const double latencyMs = std::chrono::duration<double, std::milli>(
                    uploadStart - job->started).count();
                const TLASStats& st = m_tlas.GetStats();
                std::cout << "[RT] 场景几何更新 #" << m_dynamicUpdateCount
                          << ": 实例 " << st.instanceCount
                          << ", TLAS 节点 " << st.tlasNodeCount
                          << " (深度 " << st.tlasDepth << ")"
                          << ", BLAS 节点 " << st.blasNodeCount
                          << ", 三角形 " << st.blasTriangleCount
                          << "; IO 构建 " << std::fixed << std::setprecision(1)
                          << (job->geometryMs + job->tlasMs) << " ms (快照 " << job->geometryMs
                          << " + TLAS/BLAS " << job->tlasMs << "), 上传 " << uploadMs
                          << " ms, IO 起算耗时 " << latencyMs << " ms" << std::endl;
            }
        } else if (!job->cancelled && DEBUG_INFO_LV > 0) {
            std::cerr << "[RT] 场景几何重建失败或结果无效，保留旧快照" << std::endl;
        }
    }

    // ----------2.变化稳定后发起新的IO重建（无在途任务时才投递）----------
    if (!m_job && m_observedSignature != m_geometrySignature) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - m_observedChangeTime);
        // 编辑面板拖动几何预制体时跳过防抖：让场景几何每帧跟手重建。
        // 普通场景变化仍用100ms防抖，避免连续变换反复重建。
        if (!immediate && !m_continuous && !RT_INTERACTIVE_EDIT && elapsed < kDynamicDebounce) return;

        auto job = std::make_shared<GeometryRebuildJob>();
        job->signature = m_observedSignature;
        job->buildCpuBvh = buildCpuBvh;
        job->started = Clock::now();
        std::vector<::Cubewright::Model*> models = ModelRegistry::All();
        const auto prevGeoCache = m_geoCache;
        m_job = job;

        if (DEBUG_INFO_LV > 1) {
            std::cout << "[RT] 场景签名变化：投递 IO 重建任务（模型 " << models.size()
                      << "）" << std::endl;
        }
        RL::EnqueueIOJob([job, models = std::move(models), prevGeoCache]() {
            try {
                const auto t0 = Clock::now();
                std::shared_ptr<const GeometrySnapshotCache> newGeoCache;
                job->geometry.Build(models, nullptr, nullptr, prevGeoCache.get(), &newGeoCache);
                job->geoCache = std::move(newGeoCache);
                job->geometryMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                const auto t1 = Clock::now();
                job->tlas.Build(job->geometry, job->buildCpuBvh);
                job->tlasMs = std::chrono::duration<double, std::milli>(Clock::now() - t1).count();
                job->ok = job->tlas.IsReady();
            } catch (const std::exception& e) {
                if (DEBUG_INFO_LV > 0)
                    std::cerr << "[RT] 场景几何后台重建异常: " << e.what() << std::endl;
                job->ok = false;
            } catch (...) {
                job->ok = false;
            }
            job->done.store(true, std::memory_order_release);
        });
    }
}

// 删除模型/切换场景/退出前等待在途任务结束并丢弃结果（防止IO线程读取已释放的模型）
void GeometryUpdater::WaitPending() {
    if (!m_job) return;
    while (!m_job->done.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    m_job.reset();
}

void GeometryUpdater::Reset() {
    WaitPending();
    m_buffer.Release();
    m_tlas.Clear();
    m_geometry.Clear();
    m_hasSignature = false;
    m_builtCpuBvh = true;
    m_geometrySignature = 0;
    m_observedSignature = 0;
    m_visualRevision = 0;
    m_dynamicUpdateCount = 0;
    m_geoCache.reset();
}

} // namespace Cubewright::RT
