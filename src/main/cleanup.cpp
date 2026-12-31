// src/main/cleanup.cpp
// 程序退出清理：依次释放场景、加载线程、光追/渲染管线、UI与Vulkan后端等资源。
#include "pch.h"
#include "main/cleanup.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include "loaders/resource.h"
#include "loaders/model_initer.h"
#include "projects/project_library.h"
#include "graphics/ray_tracing/render.h"
#include "graphics/ray_tracing/path_tracer.h"
#include "graphics/hybrid_renderer.h"
#include "graphics/vk.h"
#include "audio/audio_system.h"

namespace Cubewright {

// 别名
using RL = Loaders::Resource;

// 清理函数
void Cleanup(GLFWwindow* window, Camera* camera) {
    MIL::CancelAll();                     // 置取消标志：在途IO任务尽快收尾
    MIL::WaitPendingRT();                 // 等待在途光追BVH构建退出，避免释放模型后仍被读取

    // 关键：必须等GPU完成上一帧提交的所有命令，再开始销毁任何Vulkan资源。
    // 主循环退出前最后一帧已经提交但可能仍在GPU上执行；若先销毁场景SSBO/网格VBO/
    // 纹理/描述符池，GPU会访问已释放或已被复用的显存，导致设备挂起（TDR，桌面卡死）。
    VK::WaitIdle();

    Projects::Library().Shutdown();         // 场景资源（含释放光追缓冲与模型/光源）
    Audio::Shutdown();                    // 停止混音线程并关闭音频设备（须在静态对象析构前）
    RL::Shutdown();                       // 源加载器（唤醒并回收所有IO线程）
    RT::DebugRenderer::Release();         // 光追调试渲染器（计算/显示着色器、图像纹理、统计缓冲）
    RT::PathTracer::Release();            // 路径追踪器（计算/显示着色器、HDR累积纹理、材质SSBO）
    RT::HybridRenderer::Release();        // 混合渲染器（场景FBO、合成着色器）
    Camera::Delete(camera);               // 摄像机
    ModelRegistry::DeleteAll();           // 兜底释放仍在册的模型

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
