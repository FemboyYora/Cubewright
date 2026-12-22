// src/core/window.cpp
// 窗口管理：基于 GLFW 创建主窗口、设置图标与尺寸/全屏模式，并提供窗口属性查询与事件回调。
#include "pch.h"
#include "core/screenshot.h"
#include "loaders/image.h"
#include "graphics/vk.h"
#include "utils/paths.h"

namespace Cubewright {

void WINDOW::Init(int width, int height, const char* title) {

    // 在初始化时捕获主线程ID
    TaskQueue::s_MainThreadId = std::this_thread::get_id();

    // 初始化窗口（Vulkan：仅创建窗口与输入，不创建任何图形API上下文）
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    m_Window = glfwCreateWindow(width, height, "Cubewright", NULL, NULL);
    if (!m_Window) { glfwTerminate(); throw std::runtime_error("[Error] 窗口创建失败"); }

    // 设置窗口图标（标题栏/任务栏）。加载失败时保持GLFW默认图标，不影响启动
    if (auto icon = IL::LoadWindowIcon(Paths::ResourcePath("images/icon/Cubewright.png"))) {
        GLFWimage gi{};
        gi.width = icon->width;
        gi.height = icon->height;
        gi.pixels = icon->data.get();
        glfwSetWindowIcon(m_Window, 1, &gi);
    }

    // 启动时在主显示器工作区居中，避免贴到左上角看不到标题栏
    {
        GLFWmonitor* monitor = glfwGetPrimaryMonitor();
        int workX, workY, workW, workH;
        glfwGetMonitorWorkarea(monitor, &workX, &workY, &workW, &workH);
        m_WinPosX = workX + (workW - width) / 2;
        m_WinPosY = workY + (workH - height) / 2;
        if (m_WinPosX < workX) m_WinPosX = workX;
        if (m_WinPosY < workY) m_WinPosY = workY;
        glfwSetWindowPos(m_Window, m_WinPosX, m_WinPosY);
    }

    int win_width, win_height; glfwGetFramebufferSize(m_Window, &win_width, &win_height);
    m_Width = win_width; m_Height = win_height;
    m_InitMouseX = win_width / 2.0f; m_InitMouseY = win_height / 2.0f;

    // 设置GLFW回调
    glfwSetCursorPosCallback(m_Window, [](GLFWwindow* w, double x, double y) { INPUTS::MouseCallback(x, y); });
    glfwSetScrollCallback(m_Window, [](GLFWwindow* w, double x, double y) { INPUTS::ScrollCallback(y); });
    // 按键回调：用于设置界面的按键换绑捕获；以及截图快捷键触发（默认F2，可在绑定中修改）
    glfwSetKeyCallback(m_Window, [](GLFWwindow* w, int key, int scancode, int action, int mods) {
        (void)w; (void)scancode; (void)mods;
        if (INPUTS::s_IsListeningBind && action == GLFW_PRESS) {
            // Esc作为取消，不写入绑定
            if (key != GLFW_KEY_ESCAPE) {
                Settings::Data().keys[static_cast<int>(INPUTS::s_ListenTarget)] = key;
                INPUTS::RebuildKeyMappings();
            } else {
                // 标记本帧ESC已被“取消监听”消费，避免设置窗口同一帧被关闭
                INPUTS::s_EscConsumedByBind = true;
            }
            INPUTS::s_IsListeningBind = false;
            return;
        }
        if (action == GLFW_PRESS &&
            key == Settings::Data().keys[static_cast<int>(BindAction::Screenshot)]) {
            Screenshot::Request();
        }
    });
    glfwSetInputMode(m_Window, GLFW_CURSOR, GLFW_CURSOR_DISABLED);

    // 添加窗口大小回调来更新窗口
    // 窗口尺寸变化：标记交换链需要重建（Vulkan后端在下一帧重建）
    glfwSetFramebufferSizeCallback(m_Window, [](GLFWwindow* window, int width, int height) {
        (void)window; (void)width; (void)height;
        VK::OnFramebufferResize();
    });

/*
关于深度缓冲的说明
    Vulkan深度缓冲使用D32_SFLOAT（32位浮点），深度范围[0,1]。
    若深度精度不足，在远近视距差异极大时可能出现Z-fighting（远处表面与近处表面深度值被判等）。
    缓解方式包括提高深度精度（本工程场景通道使用32位浮点深度）或采用反向Z/对数深度分布。
*/

    // 检查分辨率是否支持
    m_ResolutionError = !(win_width >= 1280 && win_height >= 720);
    
    if (m_ResolutionError) {
        std::cerr << "[WARNING] 当前分辨率 " << win_width << "x" << win_height << " 低于最低要求 (1280x720)" << std::endl;
    }

}

bool WINDOW::ShouldClose() { return glfwWindowShouldClose(m_Window); }

void WINDOW::ApplyVideoSettings(int width, int height, bool fullscreen, bool vsync, int hudScale) {
    if (!m_Window) return;

    // 垂直同步（Vulkan交换链呈现模式）
    VK::SetVSync(vsync);

    // 字体缩放统一由UIScale::BeginFrame管理（响应式×HUD档位），此处不再直接设置
    (void)hudScale;

    if (fullscreen) {
        GLFWmonitor* monitor = glfwGetPrimaryMonitor();
        const GLFWvidmode* mode = glfwGetVideoMode(monitor);
        glfwSetWindowMonitor(m_Window, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
        m_Width = mode->width;
        m_Height = mode->height;
        m_IsFullscreen = true;
    } else {
        // 让窗口在主显示器工作区居中，避免贴到屏幕左上角导致标题栏不可见
        GLFWmonitor* monitor = glfwGetPrimaryMonitor();
        int workX, workY, workW, workH;
        glfwGetMonitorWorkarea(monitor, &workX, &workY, &workW, &workH);
        m_WinPosX = workX + (workW - width) / 2;
        m_WinPosY = workY + (workH - height) / 2;
        if (m_WinPosX < workX) m_WinPosX = workX;
        if (m_WinPosY < workY) m_WinPosY = workY;

        glfwSetWindowMonitor(m_Window, nullptr, m_WinPosX, m_WinPosY, width, height, GLFW_DONT_CARE);
        glfwSetWindowSize(m_Window, width, height);
        m_Width = width;
        m_Height = height;
        m_IsFullscreen = false;
    }

    // 更新分辨率支持状态
    int fb_width, fb_height;
    glfwGetFramebufferSize(m_Window, &fb_width, &fb_height);
    m_ResolutionError = !(fb_width >= 1280 && fb_height >= 720);
}

void WINDOW::ToggleFullscreen(GLFWwindow* window) {
    if(!window) return;
    if (!m_IsFullscreen) {
        // 保存窗口位置和尺寸
        UpdateWinSize(window); UpdateWindowPos(window);
        // 切换到全屏
        GLFWmonitor* monitor = glfwGetPrimaryMonitor();
        const GLFWvidmode* mode = glfwGetVideoMode(monitor);
        glfwSetWindowMonitor(window, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
    } else {
        // 恢复窗口
        glfwSetWindowMonitor(window, nullptr, m_WinPosX, m_WinPosY, m_Width, m_Height, GLFW_DONT_CARE);
    }
    m_IsFullscreen = !m_IsFullscreen;
}

void WINDOW::FullscreenTrigger(GLFWwindow* window) {
    static bool f11_last_state = false;
    bool f11_current_state = glfwGetKey(window, GLFW_KEY_F11) == GLFW_PRESS;
    if (f11_current_state && !f11_last_state) { ToggleFullscreen(window); }
    f11_last_state = f11_current_state;
}

// Setters
void WINDOW::UpdateWinSize(GLFWwindow* window) {
    glfwGetWindowSize(window, &m_Width, &m_Height);
    // 更新分辨率错误状态
    int fb_width, fb_height;
    glfwGetFramebufferSize(window, &fb_width, &fb_height);
    m_ResolutionError = !(fb_width >= 1280 && fb_height >= 720);
}

void WINDOW::UpdateWindowPos(GLFWwindow* window) { glfwGetWindowPos(window, &m_WinPosX, &m_WinPosY); }

// Getters
float WINDOW::GetAspectRatio() { return (m_Height == 0) ? 1.0f : static_cast<float>(m_Width) / m_Height; }

GLFWwindow* WINDOW::GetWindow() { return m_Window; }
float WINDOW::GetInitMouseX() { return m_InitMouseX; }
float WINDOW::GetInitMouseY() { return m_InitMouseY; }
const int WINDOW::GetWidth() { return m_Width; };
const int WINDOW::GetHeight() { return m_Height; };

}   // namespace Cubewright
