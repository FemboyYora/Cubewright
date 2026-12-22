// include/scenes/scene.h
// 运行时场景：持有场景元数据与光源列表，负责场景生命周期（Init/Cleanup）和每帧渲染调度。
// 光追几何快照/TLAS的构建与后台同步委托给 RT::GeometryUpdater；
// 场景灯光到GPU灯光列表/环境辐射的转换委托给 ray_tracing/lights。
#pragma once
#include "scenes/scene_info.h"
#include "prefabs/lights_fwd.h"
#include "graphics/ray_tracing/geometry_updater.h"

struct GLFWwindow;

namespace Cubewright {
class Camera;
class Model;
}

namespace Cubewright::Scenes {

class Scene {
public:
    explicit Scene(const SceneInfo& info);
    ~Scene();

    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    // 场景生命周期
    void Init();
    void Render(GLFWwindow* window, Camera* camera);
    void Cleanup();

    const SceneInfo& GetSceneInfo() const { return m_info; }
    const string& GetID() const { return m_info.id; }
    const string& GetName() const { return m_info.name; }

    // 模型
    void AddModel(::Cubewright::Model* model);

    // 光源
    void AddDirLight(Prefabs::DirLight* light);
    void AddPointLight(Prefabs::PointLight* light);
    void AddSpotLight(Prefabs::SpotLight* light);
    void AddSkyLight(Prefabs::SkyLight* light);
    void AddAreaLight(Prefabs::AreaLight* light);
    // 按指针移除任意类型光源（预制体删除用）
    void RemoveLight(void* light);

    // 光追几何快照/TLAS同步器（加载流程、预热、删除模型时访问）
    RT::GeometryUpdater& GetGeometryUpdater() { return m_geometryUpdater; }
    const RT::GeometryUpdater& GetGeometryUpdater() const { return m_geometryUpdater; }

private:
    SceneInfo m_info;
    std::vector<Prefabs::DirLight*> m_dirLights;
    std::vector<Prefabs::PointLight*> m_pointLights;
    std::vector<Prefabs::SpotLight*> m_spotLights;
    std::vector<Prefabs::SkyLight*> m_skyLights;
    std::vector<Prefabs::AreaLight*> m_areaLights;
    unsigned int m_lightCount = 0;
    RT::GeometryUpdater m_geometryUpdater;
};

} // namespace Cubewright::Scenes
