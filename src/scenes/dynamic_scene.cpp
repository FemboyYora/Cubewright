// src/scenes/dynamic_scene.cpp
#include "pch.h"
#include "scenes/dynamic_scene.h"
#include "resources/model.h"
#include "managers/model.h"
#include "loaders/texture.h"
#include "loaders/resource.h"
#include "graphics/rt_render.h"
#include "graphics/rt_path_tracer.h"
#include "graphics/hybrid_renderer.h"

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

// 路径追踪的环境辐射需与光栅场景 shader 一致：
// night.glsl 用 0.08 缩放光源 ambient（原值 1.5 过强，会把夜晚冲成白天），
// generic.glsl 则用原值。从场景 models.json 首个模型的 fragment shader 推断，
// 按 resourcePath 缓存，避免每帧读磁盘。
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
    } catch (...) { /* 读取失败时回退为原值 */ }
    cache[resourcePath] = scale;
    return scale;
}

// 动态场景后台重建任务：IO 线程写 CPU 结果，主线程轮询 done 后接管并上传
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

// 连续变换防抖：拖动模型时等签名稳定 100ms 后再投递 IO 重建，避免每帧重复构建
constexpr auto kDynamicDebounce = std::chrono::milliseconds(100);

uint64_t HashBytes(uint64_t hash, const void* data, size_t bytes) {
    const auto* p = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < bytes; ++i) {
        hash ^= static_cast<uint64_t>(p[i]);
        hash *= 1099511628211ull;
    }
    return hash;
}

// 场景签名：模型列表（指针/顺序）+ 各模型矩阵 + 网格数据地址/规模；任一变化即需重建快照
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

    // 动态场景：检测模型列表/变换/网格变化并在后台重建 TLAS/BLAS（主线程轮询/上传）
    UpdateRayTracingScene();

    // 视口设置
    glViewport(0, 0, WINDOW::GetWidth(), WINDOW::GetHeight());
    
    // 清除缓冲区
    glClearColor(0.1f, 0.1f, 0.1f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    // 光追视图：BVH 数据就绪时接管整个视口（ImGui 仍在其上叠加）
    if (IsRayTracingReady()) {
        if (RT_PATH_TRACING) {
            // 环境辐射取场景全局环境光：方向光 ambient + 天空光（漫射环境，经逃逸射线进入积分）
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
                    // 配置未给出有效锥角时回退到 30°/45° 默认聚光锥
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
    
    // 单次光线追踪 + 混合渲染：光栅化先画到 FBO，再用光追阴影/AO 合成到屏幕
    const bool doHybrid = RT_HYBRID && IsRayTracingReady();
    const int vw = WINDOW::GetWidth(), vh = WINDOW::GetHeight();
    if (doHybrid) RT::HybridRenderer::BeginScene(vw, vh);

    // 体积光沿用第一个聚光（体积光本身只取一个作为来源）
    SL* spotLight = m_spotLights.empty() ? nullptr : m_spotLights[0];

    // 渲染所有模型（传入全部光源，支持多光源）
    if (!MODEL_POINTERS.empty()) {
        for (auto* model : MODEL_POINTERS) {
            // 先激活着色器并设置uniform，再绘制网格。
            // Mesh::Draw中的glUniform1i只作用于当前激活的program，
            // 先绘制后设置会让纹理单元绑定到错误的着色器上。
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
        RT::PathTracerEnv env; // hybrid 只用阴影/AO，env 不参与，占位即可
        RT::HybridRenderer::Composite(m_rtTLASBuffer, m_rtScene, camera, env, lights, vw, vh);
    }
}

void DynamicScene::Cleanup() {
    // 等待并丢弃在途动态重建（IO 线程可能正在读取模型几何），随后释放 GPU/CPU 光追数据
    WaitPendingRayTracingUpdate();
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

// 阻塞入口：整理场景几何，构建 TLAS/BLAS 并上传 SSBO（全部在主线程）
void DynamicScene::BuildRayTracingGeometry() {
    m_rtTLASBuffer.Release();
    m_rtScene.Build(MODEL_POINTERS);
    m_rtTLAS.Build(m_rtScene);
    UploadRayTracingBuffers();
}

// 接管 IO 线程完成的 CPU 结果（主线程调用，纯数据移交，不触碰 GL）
void DynamicScene::InstallRayTracingGeometry(RT::StaticScene&& scene, RT::SceneTLAS&& tlas) {
    m_rtScene = std::move(scene);
    m_rtTLAS = std::move(tlas);
}

// 把 TLAS/BLAS 上传到 5 个 SSBO（主线程调用，GL 上下文必须当前），并记录当前场景签名
bool DynamicScene::UploadRayTracingBuffers() {
    m_rtTLASBuffer.Upload(m_rtTLAS);
    // 新场景几何/材质就绪：通知路径追踪器清空 HDR 累积重新采样
    if (m_rtTLASBuffer.IsValid()) RT::PathTracer::RequestReset();
    const auto now = Clock::now();
    const uint64_t sig = ComputeSceneSignature();
    m_rtSceneSignature = sig;
    m_rtObservedSignature = sig;
    m_rtObservedChangeTime = now;
    m_hasRtSignature = true;
    return m_rtTLASBuffer.IsValid();
}

// 每帧主线程调用：完成在途动态重建任务，或在签名变化稳定后发起新任务
void DynamicScene::UpdateRayTracingScene() {
    if (!m_hasRtSignature) return; // 首次场景加载尚未完成（由加载状态机安装并上传快照）
    const auto now = Clock::now();
    const uint64_t sig = ComputeSceneSignature();

    // 记录最近一次变化时间（用于防抖）
    if (sig != m_rtObservedSignature) {
        m_rtObservedSignature = sig;
        m_rtObservedChangeTime = now;
    }

    // ---------- 1. 完成在途任务：安装新快照、上传 SSBO、重置累积 ----------
    if (m_rtUpdateJob && m_rtUpdateJob->done.load(std::memory_order_acquire)) {
        auto job = m_rtUpdateJob;
        m_rtUpdateJob.reset();
        if (job->ok && !job->cancelled) {
            const auto uploadStart = Clock::now();
            m_rtScene = std::move(job->scene);
            m_rtTLAS = std::move(job->tlas);
            m_rtTLASBuffer.Upload(m_rtTLAS);
            if (m_rtTLASBuffer.IsValid()) RT::PathTracer::RequestReset();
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

    // ---------- 2. 变化稳定后发起新的 IO 重建（无在途任务时才投递） ----------
    if (!m_rtUpdateJob && m_rtObservedSignature != m_rtSceneSignature) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - m_rtObservedChangeTime);
        // 编辑面板拖动几何预制体时跳过防抖：让场景几何每帧跟手重建。
        // 普通场景变化仍用 100ms 防抖，避免连续变换反复重建。
        if (!RT_INTERACTIVE_EDIT && elapsed < kDynamicDebounce) return;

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

// 删除模型/切换场景/退出前等待在途动态任务结束并丢弃结果（防止 IO 线程读取已释放的模型）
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
