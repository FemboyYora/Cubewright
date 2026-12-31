// src/main/loop.cpp
// 程序主循环：每帧更新计时与输入、推进加载状态、渲染场景与UI、处理主线程任务队列。
#include "pch.h"
#include "main/loop.h"
#include "ui/ui_system.h"
#include "projects/project_library.h"
#include "ui/screens/loading.h"
#include "ui/main_menu/panel.h"
#include "ui/settings/window.h"
#include "ui/about_window.h"
#include "ui/dialogs/new_project_dialog.h"
#include "ui/dialogs/project_delete_dialog.h"
#include "ui/overlays/task_overlay.h"
#include "ui/overlays/player_hud.h"
#include "ui/overlays/script_overlay.h"
#include "gameplay/player_controller.h"
#include "gameplay/game_services.h"
#include "ui/operations/model_operations.h"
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
    extern string CLI_PROJECT_ID, CLI_SHOT_PATH;
    extern bool CLI_HAS_CAM;
    extern vec3 CLI_CAM_POS;
    extern float CLI_CAM_YAW, CLI_CAM_PITCH;
    extern int CLI_SHOT_FRAMES;
    unsigned int lodReportFrame = 0;
    // 自动化流程：-project自动进入场景；加载完成后应用-cam；等待-frames帧后-shot并退出
    const bool cliAuto = !CLI_PROJECT_ID.empty() || !CLI_SHOT_PATH.empty();
    if (!CLI_PROJECT_ID.empty()) UI::LoadingScreen::RequestSwitch(CLI_PROJECT_ID, true);
    bool cliWasLoading = true;
    bool cliReady = false;
    bool cliShotRequested = false;
    int cliFrames = 0;
    int cliGuardFrames = 0;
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
        // 模型导入/加载/卸载操作：分帧推进并更新全屏进度遮罩
        UI::ModelOps::Tick();

        /* 场景加载：逐帧推进状态机（主线程执行GL操作，UI保持响应）*/
        UI::LoadingScreen::Tick();

        // 命令行自动化（-project/-cam/-frames/-shot）：加载完成→覆盖相机→等待稳定→截图→退出
        if (cliAuto) {
            const bool loadingNow = UI::LoadingScreen::s_isLoading;
            if (cliWasLoading && !loadingNow) {
                cliReady = true;
                cliFrames = 0;
                if (CLI_HAS_CAM && camera) camera->ResetTo(CLI_CAM_POS, CLI_CAM_YAW, CLI_CAM_PITCH);
            }
            cliWasLoading = loadingNow;
            if (cliReady && !loadingNow && !CLI_SHOT_PATH.empty()) {
                ++cliFrames;
                if (!cliShotRequested && cliFrames >= CLI_SHOT_FRAMES) {
                    Screenshot::RequestPath(CLI_SHOT_PATH);
                    cliShotRequested = true;
                    std::cout << "[CLI] 截图请求已提交: " << CLI_SHOT_PATH << std::endl;
                }
            }
            // 安全超时保护：约120秒（7200帧）后仍未完成则退出，避免挂起
            if (++cliGuardFrames > 7200 && UI::LoadingScreen::s_isLoading) {
                std::cerr << "[CLI] 自动化流程超时退出" << std::endl;
                break;
            }
        }

        LODStats::Reset();

        /* 开始帧（等待上一帧GPU完成）*/
        if (!begin_frame(camera)) {
            glfwPollEvents();
            continue;
        }

        // 上一帧围栏已等待：安全释放本帧之前登记的延迟删除模型（如编辑面板卸载的模型/删除的预制体）
        ProcessDeferredModelUnloads();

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
        if (cliAuto && !CLI_SHOT_PATH.empty() && Screenshot::ConsumePathSaved()) break;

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
        // 兜底回收场景脚本的游戏模式（暂停菜单返回主菜单等路径）：停音频/清覆盖层/恢复光标
        GameServices::OnMainMenuFrame();
        // 主菜单阶段不经过UI::RenderLoop，需单独渲染未保存提示弹窗
        UI::UnsavedDialog::Render();
        UI::MainMenuPanel::Render();
        UI::LoadingScreen::RenderMainMenuBar();
        // 设置界面与“关于Cubewright”窗口是独立Modal，主菜单阶段也需渲染（帮助菜单可打开它们）
        UI::SettingsWindow::Render();
        UI::AboutWindow::Render();
        UI::NewProjectDialog::Render();
        UI::ProjectDeleteDialog::Render();
        UI::TaskOverlay::Render();
        return;
    }

    /* ------若以上情况都不是，那么正常渲染画面------*/

    /* 渲染UI面板*/
    UI::RenderLoop(window, camera);
    /* 全屏任务进度遮罩（模型导入/加载/卸载）：叠在所有界面之上 */
    UI::TaskOverlay::Render();

    /* 模型状态更新*/

    /* 渲染场景*/
    render_frame(window, camera);
    /* 玩家模式HUD/准星：绘制在场景与面板之上 */
    UI::PlayerHud::Render();
    /* 场景脚本驱动的2D界面（Lua UI指令，如主菜单/结算/血条HUD）：最上层 */
    UI::ScriptOverlay::Render();
}

/* <------------渲染循环------------>*/
void render_frame(GLFWwindow* window, Camera* camera) {
    // 场景渲染（光栅化/混合/路径追踪由场景与渲染后端决定）
    if(auto* project = Projects::Library().Current()) project->Render(window, camera);
}

// 输入管理
void handle_input(GLFWwindow* window, Camera* camera) {
    // 玩家控制器先处理F5进出与角色移动/视角，再走通用快捷键与编辑器相机
    Gameplay::PlayerController::HandleInput(window, camera, TIME::GetDeltaTime());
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
