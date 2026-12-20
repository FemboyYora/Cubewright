// include/scenes/dynamic_scene.h
#pragma once
#include <chrono>
#include <cstdint>
#include <memory>
#include "scenes/base.h"
#include "graphics/rt_scene.h"
#include "graphics/rt_bvh.h"

namespace Cubewright::Scenes {

// 动态光追更新任务（定义于 dynamic_scene.cpp；IO 线程重建 StaticScene + SceneTLAS）
struct RayTracingUpdateJob;

class DynamicScene : public SceneBase {
public:
    // 构造函数，接受一个SceneInfo参数
    DynamicScene(const SceneInfo& info);
    ~DynamicScene() override;
    
     // 实现纯虚函数
    // 初始化场景
    void Init() override;
    // 渲染场景
    void Render(GLFWwindow* window, Camera* camera) override;
    // 清理场景
    void Cleanup() override;
    
    // 获取场景信息
    const SceneInfo& GetSceneInfo() const { return m_info; }
    // 静态场景世界空间光追几何、材质索引、静态 BVH 与 GPU 缓冲
    // 兼容的阻塞入口：主线程一次性完成 几何整理 + BVH 构建 + SSBO 上传
    void BuildRayTracingGeometry();
    // 主线程：接管 IO 线程构建好的 CPU 光追快照与 TLAS/BLAS（不触碰 GL）
    void InstallRayTracingGeometry(RT::StaticScene&& scene, RT::SceneTLAS&& tlas);
    // 主线程：将已安装的 TLAS/BLAS 上传为 SSBO（GL），并记录当前场景签名
    bool UploadRayTracingBuffers();
    // 每帧主线程调用：检测模型列表/变换/网格变化，经防抖在 IO 线程重建 TLAS/BLAS，完成后上传并重置累积
    void UpdateRayTracingScene();
    // 等待在途动态重建任务结束并丢弃结果（删除模型/清理场景前调用，避免 IO 线程读取已释放几何）
    void WaitPendingRayTracingUpdate();
    const RT::StaticScene& GetRayTracingScene() const { return m_rtScene; }
    const RT::SceneTLAS& GetRayTracingTLAS() const { return m_rtTLAS; }
    const RT::TLASBuffer& GetRayTracingBuffer() const { return m_rtTLASBuffer; }
    bool IsRayTracingReady() const { return m_rtTLASBuffer.IsValid(); }
    const unsigned int GetLightCount() const { return m_LightCount; }
    // 获取方向光
    const std::vector<Prefabs::DirLight*>& GetDirLights() const { return m_dirLights; }
    // 获取点光源
    const std::vector<Prefabs::PointLight*>& GetPointLights() const { return m_pointLights; }
    // 获取聚光灯
    const std::vector<Prefabs::SpotLight*>& GetSpotLights() const { return m_spotLights; }
    // 获取天空光
    const std::vector<Prefabs::SkyLight*>& GetSkyLights() const { return m_skyLights; }
    // 获取面光
    const std::vector<Prefabs::AreaLight*>& GetAreaLights() const { return m_areaLights; }
    // 获取体积光

    // 添加模型
    void AddModel(::Cubewright::Model* model);
    // 添加方向光
    void AddDirLight(Prefabs::DirLight* light);
    // 添加点光源
    void AddPointLight(Prefabs::PointLight* light);
    // 添加聚光灯
    void AddSpotLight(Prefabs::SpotLight* light);
    // 添加天空光
    void AddSkyLight(Prefabs::SkyLight* light);
    // 添加面光
    void AddAreaLight(Prefabs::AreaLight* light);
    // 按指针移除任意类型光源（预制体删除用）
    void RemoveLight(void* light);
    // 添加体积光
private:
    // 场景信息
    SceneInfo m_info;
    std::vector<Prefabs::DirLight*> m_dirLights;
    std::vector<Prefabs::PointLight*> m_pointLights;
    std::vector<Prefabs::SpotLight*> m_spotLights;
    std::vector<Prefabs::SkyLight*> m_skyLights;
    std::vector<Prefabs::AreaLight*> m_areaLights;
    unsigned int m_LightCount;
    RT::StaticScene m_rtScene;
    RT::SceneTLAS m_rtTLAS;
    RT::TLASBuffer m_rtTLASBuffer;

    // 动态场景更新状态：当前快照签名 vs 最近观察到的模型签名（模型列表/矩阵/网格）
    bool m_hasRtSignature = false;
    uint64_t m_rtSceneSignature = 0;
    uint64_t m_rtObservedSignature = 0;
    std::chrono::steady_clock::time_point m_rtObservedChangeTime{};
    std::shared_ptr<RayTracingUpdateJob> m_rtUpdateJob;
    unsigned int m_rtDynamicUpdateCount = 0;
};

} // namespace Cubewright::Scenes
