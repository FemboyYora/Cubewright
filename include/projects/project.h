// include/projects/project.h
// 运行时场景：持有场景元数据与光源列表，负责场景生命周期（Init/Cleanup）和每帧渲染调度。
// 光追几何快照/TLAS的构建与后台同步委托给RT::GeometryUpdater；
// 场景灯光到GPU灯光列表/环境辐射的转换委托给ray_tracing/lights。
#pragma once
#include "projects/project_info.h"
#include "prefabs/lights_fwd.h"
#include "graphics/ray_tracing/geometry_updater.h"
#include "graphics/ray_tracing/lights.h"

struct GLFWwindow;

namespace Cubewright {
class Camera;
class Model;
}

namespace Cubewright::Projects {

class Project {
public:
    explicit Project(const ProjectInfo& info);
    ~Project();

    Project(const Project&) = delete;
    Project& operator=(const Project&) = delete;

    // 场景生命周期
    void Init();
    void Render(GLFWwindow* window, Camera* camera);
    void Cleanup();

    const ProjectInfo& GetProjectInfo() const { return m_info; }
    const string& GetID() const { return m_info.id; }
    const string& GetName() const { return m_info.name; }
    // 从存档meta同步元数据到内存ProjectInfo（主菜单编辑场景后调用）
    void SyncInfoFromArchive();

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
    // 只读访问各类光源（调试显示光源位置/线框用）
    const std::vector<Prefabs::DirLight*>& GetDirLights() const { return m_dirLights; }
    const std::vector<Prefabs::PointLight*>& GetPointLights() const { return m_pointLights; }
    const std::vector<Prefabs::SpotLight*>& GetSpotLights() const { return m_spotLights; }
    const std::vector<Prefabs::SkyLight*>& GetSkyLights() const { return m_skyLights; }
    const std::vector<Prefabs::AreaLight*>& GetAreaLights() const { return m_areaLights; }

    // 光追几何快照/TLAS同步器（加载流程、预热、删除模型时访问）
    RT::GeometryUpdater& GetGeometryUpdater() { return m_geometryUpdater; }
    const RT::GeometryUpdater& GetGeometryUpdater() const { return m_geometryUpdater; }

private:
    ProjectInfo m_info;
    std::vector<Prefabs::DirLight*> m_dirLights;
    std::vector<Prefabs::PointLight*> m_pointLights;
    std::vector<Prefabs::SpotLight*> m_spotLights;
    std::vector<Prefabs::SkyLight*> m_skyLights;
    std::vector<Prefabs::AreaLight*> m_areaLights;
    unsigned int m_lightCount = 0;
    std::vector<RT::RTVolume> m_volumes; // 场景参与介质体积（场景文件volumes[]，丁达尔效应）
    RT::GeometryUpdater m_geometryUpdater;
};

} // namespace Cubewright::Projects
