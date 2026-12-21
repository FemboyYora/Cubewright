// src/main/cleanup.cpp
#include "pch.h"
#include "main/cleanup.h"
#include "resources/model.h"
#include "loaders/resource.h"
#include "loaders/model_initer.h"
#include "managers/model.h"
#include "managers/light.h"
#include "graphics/rt_render.h"
#include "graphics/rt_path_tracer.h"
#include "graphics/hybrid_renderer.h"
#include "graphics/vk.h"

namespace Cubewright {

// 别名与外部变量声明
using RL = Loaders::Resource;
extern std::vector<Model*> MODEL_POINTERS;

// 管理器
extern SceneMng* SCENE_MNG; extern LightMng* LIGHT_MNG;
extern ModelMng* MODEL_MNG;

// 清理函数
void Cleanup(GLFWwindow* window, Camera* camera) {
    MIL::CancelAll();                     // 置取消标志：在途IO任务尽快收尾
    MIL::WaitPendingRT();                 // 等待在途光追BVH构建退出，避免释放模型后仍被读取

    // 关键：必须等GPU完成上一帧提交的所有命令，再开始销毁任何Vulkan资源。
    // 主循环退出前最后一帧已经提交但可能仍在GPU上执行；若先销毁场景SSBO/网格VBO/
    // 纹理/描述符池，GPU会访问已释放或已被复用的显存，导致设备挂起（TDR，桌面卡死）。
    VK::WaitIdle();

    SCENE_MNG->Cleanup();                 // 场景资源（含释放BVH SSBO与CPU快照）
    RL::Shutdown();                       // 源加载器（唤醒并回收所有IO线程）
    RT::DebugRenderer::Release();         // 光追调试渲染器（计算/显示着色器、图像纹理、统计缓冲）
    RT::PathTracer::Release();            // 路径追踪器（计算/显示着色器、HDR累积纹理、材质SSBO）
    RT::HybridRenderer::Release();        // 混合渲染器（场景FBO、合成着色器）
    Renderer::Cleanup();                  // 渲染器
    Camera::Delete(camera);               // 摄像机
    MODEL_MNG->RmvAllModels();            // 所有模型
    
    // 管理器
    delete SCENE_MNG; SCENE_MNG = nullptr;
    delete LIGHT_MNG; LIGHT_MNG = nullptr;
    delete MODEL_MNG; MODEL_MNG = nullptr;

    // ImGui（Vulkan后端）
    VK::ShutdownImGuiBackend();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();

    // Vulkan
    VK::Shutdown();

    // GLFW
    glfwDestroyWindow(window);
    glfwTerminate();
    
    std::cout << "[CLEANNER] 程序正常退出" << std::endl;
}
}   // namespace Cubewright
