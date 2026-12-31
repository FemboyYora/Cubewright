// src/projects/project.cpp
// 运行时场景实现：场景初始化/清理、光源与模型增删，以及光栅/混合/路径追踪渲染模式的分派。
#include "pch.h"
#include "projects/project.h"
#include "projects/project_archive.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include "loaders/model_initer.h"
#include "loaders/texture.h"
#include "graphics/ray_tracing/lights.h"
#include "graphics/ray_tracing/path_tracer.h"
#include "graphics/ray_tracing/render.h"
#include "graphics/hybrid_renderer.h"
#include "graphics/vk.h"
#include "gameplay/player_controller.h"
#include "scripting/script_system.h"
#include "ui/operations/model_operations.h"

namespace Cubewright {
extern bool RT_DEBUG;
extern bool RT_PATH_TRACING;
extern bool RT_HYBRID;
}

namespace Cubewright::Projects {

namespace {
// 光栅/混合相机运动模糊的上一帧viewProj缓存（每场景切换时重置，避免切场景首帧拉丝）
mat4 s_prevViewProj{1.0f};
bool s_hasPrevViewProj = false;
// 模型动画时钟（每场景重置，避免切场景首帧dt过大导致动画跳变）
std::chrono::steady_clock::time_point s_lastAnimTime{};
bool s_hasAnimTime = false;

// 体积光束的高处光源屏幕位置：稳定的顶置近似，避免相机转动时投影位置跳变
void FillSunScreenUV(VK::DisplaySetup& display) {
    display.sunScreenX = 0.5f;
    display.sunScreenY = 0.16f;
    display.sunVisibility = 1.0f;
}
} // namespace

Project::Project(const ProjectInfo& info) : m_info(info) {
    // 参与介质体积来自场景文件（.cwproj）的volumes[]
    if (info.archive) {
        m_volumes.reserve(info.archive->volumes.size());
        for (const auto& v : info.archive->volumes) {
            if (v.density <= 1e-6f) continue;
            RT::RTVolume gpu;
            gpu.boundsMin = vec4(v.boundsMin.x, v.boundsMin.y, v.boundsMin.z, v.density);
            gpu.boundsMax = vec4(std::max(v.boundsMin.x, v.boundsMax.x),
                                 std::max(v.boundsMin.y, v.boundsMax.y),
                                 std::max(v.boundsMin.z, v.boundsMax.z), 0.0f);
            gpu.albedo = vec4(glm::clamp(v.albedo, vec3(0.0f), vec3(1.0f)), v.anisotropy);
            m_volumes.push_back(gpu);
        }
    }
}
Project::~Project() = default;

void Project::Init() {
    s_lastAnimTime = std::chrono::steady_clock::now();
    s_hasAnimTime = true;
    for (auto* model : ModelRegistry::All()) {
        model->Init();
    }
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

void Project::Render(GLFWwindow* window, Camera* camera) {
    // 骨骼动画/morph更新：每帧推进动画时间、采样混合姿势并生成CPU蒙皮帧（路径追踪与GPU蒙皮共享同一份姿势）
    const auto animNow = std::chrono::steady_clock::now();
    float animDt = 0.0f;
    if (s_hasAnimTime) {
        animDt = std::chrono::duration<float>(animNow - s_lastAnimTime).count();
        animDt = std::clamp(animDt, 0.0f, 0.1f);
    }
    s_lastAnimTime = animNow;
    s_hasAnimTime = true;
    // 模型导入/加载/卸载操作进行中：暂停Lua脚本与骨骼动画推进。
    // 否则动画每帧改变几何签名，使光追几何更新器持续重建、模型操作永远等不到
    // “无在途任务且签名一致”的同步条件（进度条卡在99%）。操作完成后自动恢复。
    const bool modelOpBusy = UI::ModelOps::IsBusy();
    bool anyAnimating = false;
    if (!modelOpBusy) {
        // 场景Lua脚本：每帧在动画更新前推进（脚本可移动模型/播放动画，后续几何更新与渲染同帧生效）
        Scripting::ScriptSystem::Update(animDt);
        for (auto* model : ModelRegistry::All()) {
            if (!model) continue;
            model->UpdateAnimation(animDt);
            if (model->HasActiveAnimation()) anyAnimating = true;
        }
    }

    // 检测模型列表/变换/网格/动画版本变化：动画播放中跳过防抖连续异步重建；
    // 静态场景保持100ms防抖，避免重复构建。
    const bool needLiveGeometry = anyAnimating && (RT_PATH_TRACING || RT_HYBRID || RT_DEBUG);
    m_geometryUpdater.Update(false, needLiveGeometry);

    // 视口尺寸（光栅化采用离屏场景通道，呈现统一由VK后端在帧末完成）
    const int vw = WINDOW::GetWidth(), vh = WINDOW::GetHeight();
    const bool rtReady = m_geometryUpdater.IsReady();

    // 统一呈现参数与光栅/混合后处理上下文（相机矩阵用于屏幕太阳位置和相机运动模糊重投影）
    VK::DisplaySetup display = RT::PathTracer::MakeDisplaySetup();
    VK::PostProcessContext postCtx;
    if (camera) {
        const float aspect = (vh > 0) ? static_cast<float>(vw) / static_cast<float>(vh) : 1.0f;
        const mat4 viewProj = camera->GetProjectionMat(aspect) * camera->GetViewMat();
        FillSunScreenUV(display);
        postCtx.depthMode = 0; // 光栅离屏深度：NDC [0,1]
        postCtx.nearZ = camera->frustumPlane.near_plane;
        postCtx.farZ = camera->frustumPlane.far_plane;
        postCtx.cameraMotion = s_hasPrevViewProj;
        const mat4& prev = s_hasPrevViewProj ? s_prevViewProj : viewProj;
        const mat4 inv = glm::inverse(viewProj);
        std::memcpy(postCtx.prevViewProj, &prev[0][0], sizeof(float) * 16);
        std::memcpy(postCtx.invViewProj, &inv[0][0], sizeof(float) * 16);
        s_prevViewProj = viewProj;
        s_hasPrevViewProj = true;
    }
    const RT::GeometrySnapshot& geometry = m_geometryUpdater.Geometry();
    const RT::TLASBuffer& gpuGeometry = m_geometryUpdater.GpuBuffer();

    // 光追视图：BVH数据就绪时接管整个视口（ImGui仍在其上叠加）
    if (rtReady) {
        if (RT_PATH_TRACING) {
            const RT::PathTracerEnv env = RT::ApplyEnvironmentOverride(
                RT::BuildEnvironment(m_dirLights, m_skyLights, m_info.resourcePath));
            const std::vector<RT::RTLight> lights =
                RT::BuildLightList(m_dirLights, m_pointLights, m_spotLights, m_areaLights);
            RT::PathTracer::Render(gpuGeometry, geometry, camera, env, lights, m_volumes);
            return;
        }
        if (RT_DEBUG) {
            RT::DebugRenderer::Render(gpuGeometry, camera);
            return;
        }
    }

    // 单次光线追踪+混合渲染：光栅化先画到离屏场景通道，再合成为最终画面
    const bool doHybrid = RT_HYBRID && rtReady;
    if (doHybrid) {
        RT::HybridRenderer::BeginProject(vw, vh);
    } else {
        VK::BeginRasterPass(vw, vh);
    }

    // 渲染所有模型（传入全部光源，支持多光源）
    if (!ModelRegistry::All().empty()) {
        for (auto* model : ModelRegistry::All()) {
            if (!model || !model->IsVisible()) continue; // Lua setVisible(false) 隐藏的模型不参与光栅绘制
            // 先激活当前模型着色器并设置UBO常量，再绘制网格（Vulkan后端按激活着色器记录绘制）。
            model->UseShaders(
                camera,
                m_dirLights, m_spotLights, m_pointLights, m_skyLights, m_areaLights
            );
            model->DrawCall(camera);
        }
    }

    if (doHybrid) {
        // 混合渲染只用直接光的阴影可见度，环境辐射不参与，传默认值占位
        const RT::PathTracerEnv env{};
        const std::vector<RT::RTLight> lights =
            RT::BuildLightList(m_dirLights, m_pointLights, m_spotLights, m_areaLights);
        RT::HybridRenderer::Composite(gpuGeometry, geometry, camera, env, lights, vw, vh, postCtx);
    } else {
        // 结束场景光栅化通道，并选择在帧末走统一后处理（景深/运动模糊/体积雾/Bloom/色调映射/镜头效果）
        VK::EndRasterPass();
        VK::PresentRaster(display, postCtx);
    }
}

void Project::SyncInfoFromArchive() {
    if (!m_info.archive) return;
    const ArchiveMeta& m = m_info.archive->meta;
    m_info.name = m.name;
    m_info.description = m.description;
    m_info.author = m.author;
    m_info.previewImage = m.preview;
}

void Project::Cleanup() {
    // 先关闭场景脚本（on_shutdown期间模型仍有效），再复位玩家模式与销毁模型
    Scripting::ScriptSystem::Shutdown();
    // 退出玩家模式（角色/相机状态在模型销毁前复位，避免访问悬空模型）
    Gameplay::PlayerController::OnProjectCleanup();
    s_hasPrevViewProj = false;
    s_hasAnimTime = false;
    // 关键：卸载场景会销毁GPU仍可能引用的资源（光追SSBO、模型VBO/EBO、纹理缓存）。
    // 切换场景时本函数在帧首（BeginFrame之前）被调用，上一帧命令缓冲可能仍在GPU上执行；
    // 必须先等设备空闲，否则着色器访问已释放显存会挂起GPU（TDR，表现为切场景/退出卡死）。
    VK::WaitIdle();
    // 取消仍在异步加载中的预制体模型（阻塞等待其收尾并释放，避免场景清理后回调访问旧资源）
    Loaders::ModelIniter::CancelPendingPrefabLoads();
    // 等待并丢弃在途重建任务，释放GPU光追缓冲与CPU几何快照
    m_geometryUpdater.Reset();
    // 释放此前在编辑面板删除并登记延迟销毁的模型（已不在模型注册表中，不会被DeleteAll覆盖）
    ProcessDeferredModelUnloads();
    // 清理模型-确保正确释放模型资源
    ModelRegistry::DeleteAll();

    // 清理光源
    for (auto* light : m_dirLights) {
        delete light;
    }
    m_dirLights.clear();
    for (auto* light : m_pointLights) {
        delete light;
    }
    m_pointLights.clear();
    for (auto* light : m_spotLights) {
        delete light;
    }
    m_spotLights.clear();
    for (auto* light : m_skyLights) {
        delete light;
    }
    m_skyLights.clear();
    for (auto* light : m_areaLights) {
        delete light;
    }
    m_areaLights.clear();

    m_lightCount = 0;
    // 额外清理：确保纹理缓存也被清理
    TL::ClearCache();
}

void Project::AddModel(::Cubewright::Model* model) { ModelRegistry::Add(model); }

void Project::AddDirLight(Prefabs::DirLight* light) { m_dirLights.push_back(light); ++m_lightCount; }
void Project::AddPointLight(Prefabs::PointLight* light) { m_pointLights.push_back(light); ++m_lightCount; }
void Project::AddSpotLight(Prefabs::SpotLight* light) { m_spotLights.push_back(light); ++m_lightCount; }
void Project::AddSkyLight(Prefabs::SkyLight* light) { m_skyLights.push_back(light); ++m_lightCount; }
void Project::AddAreaLight(Prefabs::AreaLight* light) { m_areaLights.push_back(light); ++m_lightCount; }

void Project::RemoveLight(void* light) {
    auto eraseFrom = [light](auto& vec) {
        auto it = std::find(vec.begin(), vec.end(), light);
        if (it != vec.end()) { vec.erase(it); return true; }
        return false;
    };
    if (eraseFrom(m_dirLights)) { --m_lightCount; return; }
    if (eraseFrom(m_pointLights)) { --m_lightCount; return; }
    if (eraseFrom(m_spotLights)) { --m_lightCount; return; }
    if (eraseFrom(m_skyLights)) { --m_lightCount; return; }
    if (eraseFrom(m_areaLights)) { --m_lightCount; return; }
}

} // namespace Cubewright::Projects
