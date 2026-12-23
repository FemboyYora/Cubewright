// src/main/loop.cpp
// 程序主循环：每帧更新计时与输入、推进加载状态、渲染场景与UI、处理主线程任务队列。
#include "pch.h"
#include "main/loop.h"
#include "ui/ui_system.h"
#include "scenes/scene_library.h"
#include "ui/screens/loading.h"
#include "ui/main_menu/panel.h"
#include "ui/settings/window.h"
#include "ui/about_window.h"
#include "graphics/lod.h"
#include "graphics/vk.h"
#include "prefabs/preset_registry.h"
#include "loaders/model_initer.h"
#include "ui/panels/unsaved_dialog.h"
#include "resources/model.h"
#include "core/screenshot.h"
#include "ui/toast.h"
#include <cctype>
#include <cstring>

namespace Cubewright {

// 外部变量声明
extern bool RAY_TRACING_ENABLED, RT_DEBUG;

/* ----------------程序主循环--------------*/

void MainLoop(GLFWwindow* window, Camera* camera) {

    // 开始主循环
    extern unsigned int DEBUG_INFO_LV;
    unsigned int lodReportFrame = 0;
    while (true) {
        // 退出请求：若有未保存改动则撤销关闭并弹窗询问
        if (WINDOW::ShouldClose()) {
            UI::UnsavedDialog::OnWindowCloseRequest();
            if (WINDOW::ShouldClose()) break; // 无改动/已确认，正常退出
        }

        int processed = 0;

        /* 任务处理*/
        TaskQueue::ProcTasks(processed);
        // 异步放置自定义预制体：主线程收尾（把加载完成的模型登记进场景/实例列表）
        MIL::PollPrefabModelLoads();

        /* 场景加载：逐帧推进状态机（主线程执行GL操作，UI保持响应）*/
        UI::LoadingScreen::Tick();

        LODStats::Reset();

        /* 开始帧（等待上一帧GPU完成）*/
        if (!begin_frame(camera)) {
            glfwPollEvents();
            continue;
        }

        // 上一帧围栏已等待：安全释放本帧之前登记的延迟删除模型（如编辑面板删除的模型/预制体）
        ProcessDeferredModelDeletes();

        // 把待处理的截图请求提交给本帧后端（本帧EndFrame呈现时拷贝交换链画面）
        Screenshot::BeginFrame();

        /* 输入管理*/
        if(!UI::MainMenuPanel::s_isMainMenuPhase) handle_input(window, camera);

        /* 窗口输入设置*/
        handle_window_settings(window);

        // 更新窗口尺寸并检查分辨率
        WINDOW::UpdateWinSize(window);

        /* 渲染判断*/
        rendering_judgment(window, camera);

        // 全局提示（截图成功/失败等），所有阶段统一绘制在画面最上层
        UI::Toast::Render();

        /* 结束帧*/
        end_frame_handling(window);

        // 若本帧完成了截图回读，写入PNG并弹出提示
        Screenshot::EndFrame();

        // 每120帧输出一次LOD分层统计（仅在-debug2下）
        if (DEBUG_INFO_LV > 1 && ++lodReportFrame % 120 == 0)
            LODStats::Report(DEBUG_INFO_LV);
    }
}

// 渲染内容的判断
void rendering_judgment(GLFWwindow* window, Camera* camera) {

    // 是否处于分辨率不支持的状态
    if (!WINDOW::IsResolutionSupported()) {
        // 渲染分辨率错误的界面
        UI::RenderResolutionError();
        return;
    }
    // 场景内切换场景：全屏纯色加载画面（主菜单发起时保留菜单交互，只叠加底部进度条）
    if (UI::LoadingScreen::s_isLoading && !UI::LoadingScreen::s_fromMainMenu) {
        UI::LoadingScreen::RenderFullscreen();
        return;
    }

    // 是否处于主菜单阶段
    if (UI::MainMenuPanel::s_isMainMenuPhase) {
        // 主菜单阶段不经过UI::RenderLoop，需单独渲染未保存提示弹窗
        UI::UnsavedDialog::Render();
        UI::MainMenuPanel::Render();
        UI::LoadingScreen::RenderMainMenuBar();
        // 设置界面与“关于Cubewright”窗口是独立Modal，主菜单阶段也需渲染（帮助菜单可打开它们）
        UI::SettingsWindow::Render();
        UI::AboutWindow::Render();
        return;
    }

    /* ------若以上情况都不是，那么正常渲染画面------*/

    /* 渲染UI面板*/
    UI::RenderLoop(window, camera);

    /* 模型状态更新*/

    /* 渲染场景*/
    render_scene(window, camera);
}

/* <------------渲染循环------------>*/
void render_scene(GLFWwindow* window, Camera* camera) {
    // 场景渲染（光栅化/混合/路径追踪由场景与渲染后端决定）
    if(auto* scene = Scenes::Library().Current()) scene->Render(window, camera);
}

// 输入管理
void handle_input(GLFWwindow* window, Camera* camera) {
    INPUTS::ProcPanelKeys(window);
    INPUTS::ProcCameraKeys(window, camera, TIME::GetDeltaTime());
}
// 开始帧：等待/获取交换链图像并开启ImGui新帧
bool begin_frame(Camera* camera) {
    TIME::Update();
    if (!VK::BeginFrame()) return false;

    // ImGui新帧（Vulkan后端）；响应式缩放需在NewFrame前同步字体与全局样式
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    UI::UIScale::BeginFrame();
    ImGui::NewFrame();
    return true;
}

// 结束帧：提交ImGui绘制数据并呈现交换链
void end_frame_handling(GLFWwindow* window) {
    (void)window;
    ImGui::Render();
    VK::EndFrame();
    glfwPollEvents();
}

// 输入窗口设置
void handle_window_settings(GLFWwindow* window) {
    WINDOW::UpdateWinSize(window);       // 更新窗口尺寸
    WINDOW::FullscreenTrigger(window);   // 全屏
}
}   // Namespace Cubewright
