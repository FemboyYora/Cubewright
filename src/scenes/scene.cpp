// src/scenes/scene.cpp
// 运行时场景实现：场景初始化/清理、光源与模型增删，以及光栅/混合/路径追踪渲染模式的分派。
#include "pch.h"
#include "scenes/scene.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include "loaders/model_initer.h"
#include "loaders/texture.h"
#include "graphics/ray_tracing/lights.h"
#include "graphics/ray_tracing/path_tracer.h"
#include "graphics/ray_tracing/render.h"
#include "graphics/hybrid_renderer.h"
#include "graphics/vk.h"

namespace Cubewright {
extern bool RT_DEBUG;
extern bool RT_PATH_TRACING;
extern bool RT_HYBRID;
}

namespace Cubewright::Scenes {

Scene::Scene(const SceneInfo& info) : m_info(info) {}
Scene::~Scene() = default;

void Scene::Init() {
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

void Scene::Render(GLFWwindow* window, Camera* camera) {
    // 检测模型列表/变换/网格变化，经防抖在IO线程重建快照与TLAS，完成后主线程上传
    m_geometryUpdater.Update();

    // 视口尺寸（光栅化采用离屏场景通道，呈现统一由VK后端在帧末完成）
    const int vw = WINDOW::GetWidth(), vh = WINDOW::GetHeight();
    const bool rtReady = m_geometryUpdater.IsReady();
    const RT::GeometrySnapshot& geometry = m_geometryUpdater.Geometry();
    const RT::TLASBuffer& gpuGeometry = m_geometryUpdater.GpuBuffer();

    // 光追视图：BVH数据就绪时接管整个视口（ImGui仍在其上叠加）
    if (rtReady) {
        if (RT_PATH_TRACING) {
            const RT::PathTracerEnv env =
                RT::BuildEnvironment(m_dirLights, m_skyLights, m_info.resourcePath);
            const std::vector<RT::RTLight> lights =
                RT::BuildLightList(m_dirLights, m_pointLights, m_spotLights, m_areaLights);
            RT::PathTracer::Render(gpuGeometry, geometry, camera, env, lights);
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
        RT::HybridRenderer::BeginScene(vw, vh);
    } else {
        VK::BeginSceneRaster(vw, vh);
    }

    // 渲染所有模型（传入全部光源，支持多光源）
    if (!ModelRegistry::All().empty()) {
        for (auto* model : ModelRegistry::All()) {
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
        RT::HybridRenderer::Composite(gpuGeometry, geometry, camera, env, lights, vw, vh);
    } else {
        // 结束场景光栅化通道，并选择在帧末呈现离屏场景颜色
        VK::EndSceneRaster();
        VK::PresentRaster();
    }
}

void Scene::Cleanup() {
    // 关键：卸载场景会销毁GPU仍可能引用的资源（光追SSBO、模型VBO/EBO、纹理缓存）。
    // 切换场景时本函数在帧首（BeginFrame之前）被调用，上一帧命令缓冲可能仍在GPU上执行；
    // 必须先等设备空闲，否则着色器访问已释放显存会挂起GPU（TDR，表现为切场景/退出卡死）。
    VK::WaitIdle();
    // 取消仍在异步加载中的预制体模型（阻塞等待其收尾并释放，避免场景清理后回调访问旧资源）
    Loaders::ModelIniter::CancelPendingPrefabLoads();
    // 等待并丢弃在途重建任务，释放GPU光追缓冲与CPU几何快照
    m_geometryUpdater.Reset();
    // 释放此前在编辑面板删除并登记延迟销毁的模型（已不在模型注册表中，不会被 DeleteAll 覆盖）
    ProcessDeferredModelDeletes();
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

void Scene::AddModel(::Cubewright::Model* model) { ModelRegistry::Add(model); }

void Scene::AddDirLight(Prefabs::DirLight* light) { m_dirLights.push_back(light); ++m_lightCount; }
void Scene::AddPointLight(Prefabs::PointLight* light) { m_pointLights.push_back(light); ++m_lightCount; }
void Scene::AddSpotLight(Prefabs::SpotLight* light) { m_spotLights.push_back(light); ++m_lightCount; }
void Scene::AddSkyLight(Prefabs::SkyLight* light) { m_skyLights.push_back(light); ++m_lightCount; }
void Scene::AddAreaLight(Prefabs::AreaLight* light) { m_areaLights.push_back(light); ++m_lightCount; }

void Scene::RemoveLight(void* light) {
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

} // namespace Cubewright::Scenes
