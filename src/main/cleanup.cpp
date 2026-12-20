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
    SCENE_MNG->Cleanup();                 // 场景资源（含释放BVH SSBO与CPU快照）
    RL::Shutdown();                       // 源加载器（唤醒并回收所有IO线程）
    glFinish();                           // 确保所有GL资源释放完成（清理在主线程）
    RT::DebugRenderer::Release();         // 光追调试渲染器（计算/显示着色器、图像纹理、统计缓冲）
    RT::PathTracer::Release();            // 路径追踪器（计算/显示着色器、HDR 累积纹理、材质 SSBO）
    RT::HybridRenderer::Release();        // 混合渲染器（场景FBO、合成着色器）
    Renderer::Cleanup();                  // 渲染器
    Camera::Delete(camera);               // 摄像机
    MODEL_MNG->RmvAllModels();            // 所有模型
    
    // 管理器
    delete SCENE_MNG; SCENE_MNG = nullptr;
    delete LIGHT_MNG; LIGHT_MNG = nullptr;
    delete MODEL_MNG; MODEL_MNG = nullptr;

    // ImGui
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    
    // GLFW
    glfwDestroyWindow(window);
    glfwTerminate();
    
    std::cout << "[CLEANNER] 程序正常退出" << std::endl;
}
}   // namespace Cubewright
