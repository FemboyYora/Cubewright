// src/scenes/dynamic_scene.cpp
#include "pch.h"
#include "scenes/dynamic_scene.h"
#include "resources/model.h"
#include "resources/material.h"
#include "resources/texture.h"
#include "managers/model.h"
#include "loaders/texture.h"
#include "loaders/resource.h"
#include "graphics/rt_render.h"
#include "graphics/rt_path_tracer.h"
#include "graphics/hybrid_renderer.h"
#include "graphics/vk.h"
#include "loaders/model_initer.h"

#include <chrono>
#include <iomanip>
#include <thread>

namespace Cubewright {
    extern Managers::ModelMng* MODEL_MNG;
    extern std::vector<Model*> MODEL_POINTERS;
    extern bool RT_DEBUG;
    extern bool RT_PATH_TRACING;
    extern bool RT_HYBRID;
    extern bool RT_INTERACTIVE_EDIT;
    extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::Scenes {

// 路径追踪的环境辐射需与光栅场景shader一致：
// night.slang用0.08缩放光源ambient（原值1.5过强，会把夜晚冲成白天），
// generic.slang则用原值。从场景models.json首个模型的fragment shader推断，
// 按resourcePath缓存，避免每帧读磁盘。
static float PTAmbientScale(const string& resourcePath) {
    static std::unordered_map<string, float> cache;
    auto it = cache.find(resourcePath);
    if (it != cache.end()) return it->second;
    float scale = 1.0f;
    try {
        const fs::path p = fs::path(resourcePath) / "models" / "models.json";
        if (fs::exists(p)) {
            std::ifstream in(p);
            json j; in >> j;
            if (j.is_array() && !j.empty() && j[0].contains("shaders")) {
                const string fsh = j[0]["shaders"].value("fragment", string(""));
                if (fsh.find("night") != string::npos) scale = 0.08f;
            }
        }
    } catch (...) { /* 读取失败时回退为原值*/ }
    cache[resourcePath] = scale;
    return scale;
}

// 动态场景后台重建任务：IO线程写CPU结果，主线程轮询done后接管并上传
struct RayTracingUpdateJob {
    RT::StaticScene scene;
    RT::SceneTLAS tlas;
    std::atomic<bool> done{false};
    bool ok = false;
    bool cancelled = false;
    uint64_t signature = 0;
    double sceneMs = 0.0;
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

// 场景签名：模型列表（指针/顺序）+各模型矩阵+网格数据地址/规模；任一变化即需重建快照
uint64_t ComputeSceneSignature() {
    uint64_t hash = 1469598103934665603ull;
    const size_t count = MODEL_POINTERS.size();
    hash = HashBytes(hash, &count, sizeof(count));
    for (::Cubewright::Model* model : MODEL_POINTERS) {
        const uintptr_t ptr = reinterpret_cast<uintptr_t>(model);
        hash = HashBytes(hash, &ptr, sizeof(ptr));
        if (!model) continue;
        const mat4& m = model->GetModelMatrix();
        hash = HashBytes(hash, &m, sizeof(m));
        const Managers::MeshArray& meshes = model->GetMeshes();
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
                hash = HashBytes(hash, &mat->diffuse, sizeof(mat->diffuse));
                hash = HashBytes(hash, &mat->specular, sizeof(mat->specular));
                hash = HashBytes(hash, &mat->emission, sizeof(mat->emission));
                hash = HashBytes(hash, &mat->shininess, sizeof(mat->shininess));
                hash = HashBytes(hash, &mat->opacity, sizeof(mat->opacity));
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
} // namespace

DynamicScene::DynamicScene(const SceneInfo& info) 
    : m_info(info), SceneBase(info), m_LightCount(0) {
}

DynamicScene::~DynamicScene() {
    WaitPendingRayTracingUpdate();
}
void DynamicScene::Init() {
    // 初始化场景中的模型
    for (auto* model : MODEL_POINTERS) {
        model->Init();
    }
    // 初始化光源
    for (auto* light : m_dirLights) {
        light->Init();
    }
    for (auto* light : m_pointLights) {
        light->Init();
    }
    for (auto* light : m_spotLights) {
        light->Init();
    }
    for (auto* light : m_skyLights) {
        light->Init();
    }
    for (auto* light : m_areaLights) {
        light->Init();
    }
}

void DynamicScene::Render(GLFWwindow* window, Camera* camera) {

    // 动态场景：检测模型列表/变换/网格变化并在后台重建TLAS/BLAS（主线程轮询/上传）
    UpdateRayTracingScene();

    // 视口尺寸（Vulkan：光栅化采用离屏场景通道，呈现统一由VK后端在帧末完成）
    const int vw = WINDOW::GetWidth(), vh = WINDOW::GetHeight();

    // 光追视图：BVH数据就绪时接管整个视口（ImGui仍在其上叠加）
    if (IsRayTracingReady()) {
        if (RT_PATH_TRACING) {
            // 环境辐射取场景全局环境光：方向光ambient+天空光（漫射环境，经逃逸射线进入积分）
            vec3 ambient(0.0f);
            for (auto* light : m_dirLights) if (light) ambient += light->ambient;
            for (auto* light : m_skyLights) if (light) ambient += light->color * light->intensity;
            if (glm::dot(ambient, ambient) < 1e-6f) ambient = vec3(0.5f);
            RT::PathTracerEnv env;
            const float ambScale = PTAmbientScale(m_info.resourcePath);
            env.sky = ambient * ambScale;
            env.ground = ambient * ambScale * 0.3f;

            // 显式直接光采样的灯光列表：方向光/点光/聚光/面光（天空光/环境光仍由环境辐射表示）
            std::vector<RT::RTLight> lights;
            lights.reserve(m_dirLights.size() + m_pointLights.size() + m_spotLights.size() + m_areaLights.size());

            for (auto* light : m_dirLights) {
                if (!light) continue;
                const vec3 color = glm::max(light->diffuse, vec3(0.0f)) * std::max(light->intensity, 0.0f);
                if (glm::dot(color, color) < 1e-10f) continue;
                vec3 dir = light->direction;
                const float len = glm::length(dir);
                dir = len > 1e-6f ? dir / len : vec3(0.0f, -1.0f, 0.0f);
                RT::RTLight gpu;
                gpu.positionType = vec4(light->position, 0.0f);
                gpu.direction = vec4(dir, 0.0f);
                gpu.colorIntensity = vec4(color, 0.0f);
                lights.push_back(gpu);
            }
            for (auto* light : m_pointLights) {
                if (!light) continue;
                const vec3 color = glm::max(light->diffuse, vec3(0.0f)) * std::max(light->intensity, 0.0f);
                if (glm::dot(color, color) < 1e-10f) continue;
                RT::RTLight gpu;
                gpu.positionType = vec4(light->position, 1.0f);
                gpu.colorIntensity = vec4(color, 0.0f);
                gpu.attenuation = vec4(light->constant, light->linear, light->quadratic, 0.0f);
                lights.push_back(gpu);
            }
            for (auto* light : m_spotLights) {
                if (!light) continue;
                const vec3 color = glm::max(light->diffuse, vec3(0.0f)) * std::max(light->intensity, 0.0f);
                if (glm::dot(color, color) < 1e-10f) continue;
                vec3 dir = light->direction;
                const float len = glm::length(dir);
                dir = len > 1e-6f ? dir / len : vec3(0.0f, -1.0f, 0.0f);
                float cosInner = std::cos(glm::radians(light->cutOff));
                float cosOuter = std::cos(glm::radians(light->outerCutOff));
                if (!(cosInner > cosOuter)) {
                    // 配置未给出有效锥角时回退到30°/45°默认聚光锥
                    cosInner = 0.8660254f;
                    cosOuter = 0.7071068f;
                }
                RT::RTLight gpu;
                gpu.positionType = vec4(light->position, 2.0f);
                gpu.direction = vec4(dir, 0.0f);
                gpu.colorIntensity = vec4(color, 0.0f);
                gpu.attenuation = vec4(light->constant, light->linear, light->quadratic, 0.0f);
                gpu.spot = vec4(cosInner, cosOuter, 0.0f, 0.0f);
                lights.push_back(gpu);
            }
            for (auto* light : m_areaLights) {
                if (!light) continue;
                const vec3 color = glm::max(light->color, vec3(0.0f)) * std::max(light->intensity, 0.0f);
                if (glm::dot(color, color) < 1e-10f) continue;
                // 归一化切向，并把原始切向长度并入有效半宽高，保持与光栅近似一致的矩形范围
                vec3 right = light->right;
                float rightLen = glm::length(right);
                if (rightLen > 1e-6f) right /= rightLen;
                else { right = vec3(1.0f, 0.0f, 0.0f); rightLen = 1.0f; }
                vec3 up = light->up;
                float upLen = glm::length(up);
                if (upLen > 1e-6f) up /= upLen;
                else { up = vec3(0.0f, 0.0f, 1.0f); upLen = 1.0f; }
                vec3 areaDir = light->direction;
                const float areaDirLen = glm::length(areaDir);
                areaDir = areaDirLen > 1e-6f ? areaDir / areaDirLen : vec3(0.0f, -1.0f, 0.0f);
                RT::RTLight gpu;
                gpu.positionType = vec4(light->position, 3.0f);
                gpu.direction = vec4(areaDir, 0.0f);
                gpu.colorIntensity = vec4(color, 0.0f);
                gpu.areaRight = vec4(right, light->halfSize.x * rightLen);
                gpu.areaUp = vec4(up, light->halfSize.y * upLen);
                lights.push_back(gpu);
            }

            RT::PathTracer::Render(m_rtTLASBuffer, m_rtScene, camera, env, lights);
            return;
        }
        if (RT_DEBUG) {
            RT::DebugRenderer::Render(m_rtTLASBuffer, camera);
            return;
        }
    }
    
    // 单次光线追踪+混合渲染：光栅化先画到离屏场景通道，再合成为最终画面
    const bool doHybrid = RT_HYBRID && IsRayTracingReady();
    if (doHybrid) {
        RT::HybridRenderer::BeginScene(vw, vh);
    } else {
        VK::BeginSceneRaster(vw, vh);
    }

    // 体积光沿用第一个聚光（体积光本身只取一个作为来源）
    SL* spotLight = m_spotLights.empty() ? nullptr : m_spotLights[0];

    // 渲染所有模型（传入全部光源，支持多光源）
    if (!MODEL_POINTERS.empty()) {
        for (auto* model : MODEL_POINTERS) {
            // 先激活当前模型着色器并设置UBO常量，再绘制网格（Vulkan后端按激活着色器记录绘制）。
            model->UseShaders(
                camera,
                m_dirLights, m_spotLights, m_pointLights, m_skyLights, m_areaLights
            );
            model->DrawCall(camera);
        }
    }

    if (doHybrid) {
        // 构造光追灯光列表（方向/点/聚/面光），与路径追踪分支一致
        std::vector<RT::RTLight> lights;
        lights.reserve(m_dirLights.size() + m_pointLights.size() + m_spotLights.size() + m_areaLights.size());
        for (auto* light : m_dirLights) {
            if (!light) continue;
            const vec3 color = glm::max(light->diffuse, vec3(0.0f)) * std::max(light->intensity, 0.0f);
            if (glm::dot(color, color) < 1e-10f) continue;
            vec3 dir = light->direction;
            const float len = glm::length(dir);
            dir = len > 1e-6f ? dir / len : vec3(0.0f, -1.0f, 0.0f);
            RT::RTLight gpu;
            gpu.positionType = vec4(light->position, 0.0f);
            gpu.direction = vec4(dir, 0.0f);
            gpu.colorIntensity = vec4(color, 0.0f);
            lights.push_back(gpu);
        }
        for (auto* light : m_pointLights) {
            if (!light) continue;
            const vec3 color = glm::max(light->diffuse, vec3(0.0f)) * std::max(light->intensity, 0.0f);
            if (glm::dot(color, color) < 1e-10f) continue;
            RT::RTLight gpu;
            gpu.positionType = vec4(light->position, 1.0f);
            gpu.colorIntensity = vec4(color, 0.0f);
            gpu.attenuation = vec4(light->constant, light->linear, light->quadratic, 0.0f);
            lights.push_back(gpu);
        }
        for (auto* light : m_spotLights) {
            if (!light) continue;
            const vec3 color = glm::max(light->diffuse, vec3(0.0f)) * std::max(light->intensity, 0.0f);
            if (glm::dot(color, color) < 1e-10f) continue;
            vec3 dir = light->direction;
            const float len = glm::length(dir);
            dir = len > 1e-6f ? dir / len : vec3(0.0f, -1.0f, 0.0f);
            RT::RTLight gpu;
            gpu.positionType = vec4(light->position, 2.0f);
            gpu.direction = vec4(dir, 0.0f);
            gpu.colorIntensity = vec4(color, 0.0f);
            gpu.attenuation = vec4(light->constant, light->linear, light->quadratic, 0.0f);
            gpu.spot = vec4(light->cutOff, light->outerCutOff, 0.0f, 0.0f);
            lights.push_back(gpu);
        }
        for (auto* light : m_areaLights) {
            if (!light) continue;
            const vec3 color = glm::max(light->color, vec3(0.0f)) * std::max(light->intensity, 0.0f);
            if (glm::dot(color, color) < 1e-10f) continue;
            vec3 right = light->right, up = light->up;
            float rl = glm::length(right); right = rl > 1e-6f ? right / rl : vec3(1,0,0);
            float ul = glm::length(up); up = ul > 1e-6f ? up / ul : vec3(0,0,1);
            vec3 dir = light->direction;
            dir = glm::length(dir) > 1e-6f ? glm::normalize(dir) : vec3(0,-1,0);
            RT::RTLight gpu;
            gpu.positionType = vec4(light->position, 3.0f);
            gpu.direction = vec4(dir, 0.0f);
            gpu.colorIntensity = vec4(color, 0.0f);
            gpu.areaRight = vec4(right, light->halfSize.x * rl);
            gpu.areaUp = vec4(up, light->halfSize.y * ul);
            lights.push_back(gpu);
        }
        RT::PathTracerEnv env; // hybrid只用阴影/AO，env不参与，占位即可
        RT::HybridRenderer::Composite(m_rtTLASBuffer, m_rtScene, camera, env, lights, vw, vh);
    } else {
        // 结束场景光栅化通道，并选择在帧末呈现离屏场景颜色
        VK::EndSceneRaster();
        VK::PresentRaster();
    }
}

void DynamicScene::Cleanup() {
    // 关键：卸载场景会销毁GPU仍可能引用的资源（光追SSBO、模型VBO/EBO、纹理缓存）。
    // 切换场景时本函数在帧首（BeginFrame之前）被调用，上一帧命令缓冲可能仍在GPU上执行；
    // 必须先等设备空闲，否则着色器访问已释放显存会挂起GPU（TDR，表现为切场景/退出卡死）。
    VK::WaitIdle();
    // 取消仍在异步加载中的预制体模型（阻塞等待其收尾并释放，避免场景清理后回调访问旧资源）
    Loaders::ModelIniter::CancelPendingPrefabLoads();
    // 等待并丢弃在途动态重建（IO线程可能正在读取模型几何）
    WaitPendingRayTracingUpdate();
    // 释放此前在编辑面板删除并登记延迟销毁的模型（已不在MODEL_POINTERS中，不会被RmvAllModels覆盖）
    ProcessDeferredModelDeletes();
    m_rtTLASBuffer.Release();
    m_rtTLAS.Clear();
    m_rtScene.Clear();
    m_hasRtSignature = false;
    m_rtSceneSignature = 0;
    m_rtObservedSignature = 0;
    m_rtDynamicUpdateCount = 0;

    // 清理模型-确保正确释放模型资源
    MODEL_MNG->RmvAllModels();

    // 清理光源
    for (auto* light : m_dirLights) {
        if (light) {
            delete light;
        }
    }
    m_dirLights.clear();
    
    for (auto* light : m_pointLights) {
        if (light) {
            delete light;
        }
    }
    m_pointLights.clear();
    
    for (auto* light : m_spotLights) {
        if (light) {
            delete light;
        }
    }
    m_spotLights.clear();
    
    for (auto* light : m_skyLights) {
        if (light) {
            delete light;
        }
    }
    m_skyLights.clear();

    // 清理面光
    for (auto* light : m_areaLights) {
        if (light) delete light;
    }
    m_areaLights.clear();

    m_LightCount = 0; 
    // 额外清理：确保纹理缓存也被清理
    TL::ClearCache();
}

// 阻塞入口：整理场景几何，构建TLAS/BLAS并上传SSBO（全部在主线程）
void DynamicScene::BuildRayTracingGeometry() {
    m_rtTLASBuffer.Release();
    m_rtScene.Build(MODEL_POINTERS);
    m_rtTLAS.Build(m_rtScene);
    UploadRayTracingBuffers();
}

// 接管IO线程完成的CPU结果（主线程调用，纯数据移交，不触碰GL）
void DynamicScene::InstallRayTracingGeometry(RT::StaticScene&& scene, RT::SceneTLAS&& tlas) {
    m_rtScene = std::move(scene);
    m_rtTLAS = std::move(tlas);
}

// 把TLAS/BLAS上传到5个SSBO（主线程调用，GL上下文必须当前），并记录当前场景签名
bool DynamicScene::UploadRayTracingBuffers() {
    // 整场景加载：清空上一快照追踪，使加载后的首快照必为“非刚性切换”（路径追踪全屏重置历史）
    m_rtTLASBuffer.ClearSnapshotTracking();
    m_rtTLASBuffer.Upload(m_rtTLAS);
    // 新场景几何/材质就绪：通知路径追踪器清空HDR累积重新采样
    if (m_rtTLASBuffer.IsValid()) RT::PathTracer::RequestReset();
    const auto now = Clock::now();
    const uint64_t sig = ComputeSceneSignature();
    m_rtSceneSignature = sig;
    m_rtObservedSignature = sig;
    m_rtObservedChangeTime = now;
    m_hasRtSignature = true;
    return m_rtTLASBuffer.IsValid();
}

bool DynamicScene::HasInFlightRayTracingUpdate() const {
    return m_rtUpdateJob && !m_rtUpdateJob->done.load(std::memory_order_acquire);
}

bool DynamicScene::TickRayTracingUpdateForLoad() {
    if (!m_hasRtSignature) return true;
    UpdateRayTracingScene(true);
    // 完成一次安装后若无在途任务且签名一致，则当前GPU快照已与场景同步
    return !m_rtUpdateJob && m_rtObservedSignature == m_rtSceneSignature;
}

// 每帧主线程调用：完成在途动态重建任务，或在签名变化稳定后发起新任务
void DynamicScene::UpdateRayTracingScene(bool immediate) {
    if (!m_hasRtSignature) return; // 首次场景加载尚未完成（由加载状态机安装并上传快照）
    const auto now = Clock::now();
    const uint64_t sig = ComputeSceneSignature();

    // 记录最近一次变化时间（用于防抖）
    if (sig != m_rtObservedSignature) {
        m_rtObservedSignature = sig;
        m_rtObservedChangeTime = now;
    }

    // ----------1.完成在途任务：安装新快照、上传SSBO、重置累积----------
    if (m_rtUpdateJob && m_rtUpdateJob->done.load(std::memory_order_acquire)) {
        auto job = m_rtUpdateJob;
        m_rtUpdateJob.reset();
        if (job->ok && !job->cancelled) {
            const auto uploadStart = Clock::now();
            m_rtScene = std::move(job->scene);
            m_rtTLAS = std::move(job->tlas);
            // 不在此处显式RequestReset：PathTracer通过TLAS代际变化自行判定——
            // 仅实例刚体变换（拖动/旋转/缩放）时保留NRD历史并用实例级运动向量重投影；
            // 实例增删/几何拓扑变化时才全屏重置累积与历史。
            m_rtTLASBuffer.Upload(m_rtTLAS);
            const double uploadMs = std::chrono::duration<double, std::milli>(
                Clock::now() - uploadStart).count();
            // 快照对应的是任务捕获时的签名；若期间又有变化，下一帧会继续触发重建
            m_rtSceneSignature = job->signature;
            ++m_rtDynamicUpdateCount;
            if (DEBUG_INFO_LV > 0) {
                const double latencyMs = std::chrono::duration<double, std::milli>(
                    uploadStart - job->started).count();
                const RT::TLASStats& st = m_rtTLAS.GetStats();
                std::cout << "[RT] 动态场景更新 #" << m_rtDynamicUpdateCount
                          << ": 实例 " << st.instanceCount
                          << ", TLAS 节点 " << st.tlasNodeCount
                          << " (深度 " << st.tlasDepth << ")"
                          << ", BLAS 节点 " << st.blasNodeCount
                          << ", 三角形 " << st.blasTriangleCount
                          << "; IO 构建 " << std::fixed << std::setprecision(1)
                          << (job->sceneMs + job->tlasMs) << " ms (场景 " << job->sceneMs
                          << " + TLAS/BLAS " << job->tlasMs << "), 上传 " << uploadMs
                          << " ms, IO 起算耗时 " << latencyMs << " ms" << std::endl;
            }
        } else if (!job->cancelled && DEBUG_INFO_LV > 0) {
            std::cerr << "[RT] 动态场景重建失败或结果无效，保留旧快照" << std::endl;
        }
    }

    // ----------2.变化稳定后发起新的IO重建（无在途任务时才投递）----------
    if (!m_rtUpdateJob && m_rtObservedSignature != m_rtSceneSignature) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - m_rtObservedChangeTime);
        // 编辑面板拖动几何预制体时跳过防抖：让场景几何每帧跟手重建。
        // 普通场景变化仍用100ms防抖，避免连续变换反复重建。
        if (!immediate && !RT_INTERACTIVE_EDIT && elapsed < kDynamicDebounce) return;

        auto job = std::make_shared<RayTracingUpdateJob>();
        job->signature = m_rtObservedSignature;
        job->started = Clock::now();
        std::vector<::Cubewright::Model*> models = MODEL_POINTERS;
        m_rtUpdateJob = job;

        if (DEBUG_INFO_LV > 1) {
            std::cout << "[RT] 动态场景签名变化：投递 IO 重建任务（模型 " << models.size()
                      << "）" << std::endl;
        }
        RL::EnqueueIOJob([job, models = std::move(models)]() {
            try {
                const auto t0 = Clock::now();
                job->scene.Build(models);
                job->sceneMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                const auto t1 = Clock::now();
                job->tlas.Build(job->scene);
                job->tlasMs = std::chrono::duration<double, std::milli>(Clock::now() - t1).count();
                job->ok = job->tlas.IsReady();
            } catch (const std::exception& e) {
                if (DEBUG_INFO_LV > 0)
                    std::cerr << "[RT] 动态场景后台重建异常: " << e.what() << std::endl;
                job->ok = false;
            } catch (...) {
                job->ok = false;
            }
            job->done.store(true, std::memory_order_release);
        });
    }
}

// 删除模型/切换场景/退出前等待在途动态任务结束并丢弃结果（防止IO线程读取已释放的模型）
void DynamicScene::WaitPendingRayTracingUpdate() {
    if (!m_rtUpdateJob) return;
    while (!m_rtUpdateJob->done.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    m_rtUpdateJob.reset();
}

// 添加模型
void DynamicScene::AddModel(::Cubewright::Model* model) { MODEL_POINTERS.push_back(model); }
// 添加方向光
void DynamicScene::AddDirLight(Prefabs::DirLight* light) { m_dirLights.push_back(light); m_LightCount++; }
// 添加点光源
void DynamicScene::AddPointLight(Prefabs::PointLight* light) { m_pointLights.push_back(light); m_LightCount++; }
// 添加聚光灯
void DynamicScene::AddSpotLight(Prefabs::SpotLight* light) { m_spotLights.push_back(light); m_LightCount++; }
// 添加天空光
void DynamicScene::AddSkyLight(Prefabs::SkyLight* light) { m_skyLights.push_back(light); m_LightCount++; }
// 添加面光
void DynamicScene::AddAreaLight(Prefabs::AreaLight* light) { m_areaLights.push_back(light); m_LightCount++; }
// 按指针移除任意类型光源（预制体删除用）
void DynamicScene::RemoveLight(void* light) {
    auto eraseFrom = [light](auto& vec) {
        auto it = std::find(vec.begin(), vec.end(), light);
        if (it != vec.end()) { vec.erase(it); return true; }
        return false;
    };
    if (eraseFrom(m_dirLights)) { m_LightCount--; return; }
    if (eraseFrom(m_pointLights)) { m_LightCount--; return; }
    if (eraseFrom(m_spotLights)) { m_LightCount--; return; }
    if (eraseFrom(m_skyLights)) { m_LightCount--; return; }
    if (eraseFrom(m_areaLights)) { m_LightCount--; return; }
}
// 添加体积光

} // namespace Cubewright::Scenes
