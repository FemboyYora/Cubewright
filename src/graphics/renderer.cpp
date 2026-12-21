// src/graphics/renderer.cpp
// Cubewright渲染器前端（Vulkan）：帧起止与ImGui新帧驱动。
#include "pch.h"
#include "graphics/renderer.h"
#include "graphics/vk.h"
#include "ui/uiscale.h"
#include "ui/main_menu/panel.h"

namespace Cubewright {

void Renderer::Init() {
    // Vulkan后端已在主初始化流程中通过VK::Init创建，这里无需额外状态设置
}

void Renderer::Cleanup() {
    if (m_QuadShader) { delete m_QuadShader; m_QuadShader = nullptr; }
}

bool Renderer::BeginFrame() {
    // Vulkan：等待上一帧完成、获取交换链图像并开始命令录制
    if (!VK::BeginFrame()) return false;

    // ImGui新帧（Vulkan后端）
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    // 响应式缩放：必须在NewFrame之前同步字体与全局样式
    UI::UIScale::BeginFrame();
    ImGui::NewFrame();
    return true;
}

void Renderer::EndFrame(GLFWwindow* window) {
    (void)window;
    // 结束ImGui帧并生成绘制数据；VK::EndFrame会在交换链呈现通道中绘制结果并提交呈现
    ImGui::Render();
    VK::EndFrame();
}

void Renderer::RenderFullscreenQuad() {
    // Vulkan后端：全屏呈现统一在VK::EndFrame的呈现通道完成（PresentRaster/Accumulation/Debug/Hybrid）
}

}   // namespace Cubewright
