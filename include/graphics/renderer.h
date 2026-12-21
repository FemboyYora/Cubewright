// include/graphics/renderer.h
#pragma once

namespace Cubewright {

// 向前声明
class Shader;

class Renderer {
// private
    inline static Shader* m_QuadShader = nullptr;

public:
    inline static bool s_isFirstLoad = true;

    static void Init();  // 初始化渲染器（Vulkan后端由VK::Init完成，这里仅保留钩子）
    static void Cleanup();
    // 开始一帧的渲染：等待/获取交换链图像并开启ImGui新帧；窗口最小化等不可渲染时返回false
    static bool BeginFrame();
    // 结束一帧的渲染：提交ImGui绘制数据并呈现（Vulkan交换链）
    static void EndFrame(GLFWwindow* window);
    static void RenderFullscreenQuad();  // 兼容空实现（全屏呈现由VK后端内部完成）
};
}   // namespace Cubewright
