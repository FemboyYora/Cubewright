// src/ui/screens/loading.cpp
// 加载界面：分阶段推进场景模型加载、场景状态恢复与路径追踪预热，显示进度条并切换到编辑模式。
#include "pch.h"
#include "scripting/script_system.h"
#include "ui/screens/loading.h"
#include "ui/main_menu/panel.h"
#include "projects/project_library.h"
#include "loaders/model_initer.h"
#include "loaders/font.h"
#include "utils/font_defines.h"
#include "prefabs/preset_registry.h"
#include "graphics/ray_tracing/path_tracer.h"

namespace Cubewright {
    extern bool RT_PATH_TRACING;
    extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::UI {

// 加载收尾/预热子阶段（逐帧推进一个耗时步骤，保持进度条刷新与事件响应）
static int s_phaseStep = 0;
static int s_warmupFrames = 0;
static Projects::Project* s_warmupProject = nullptr;

void LoadingScreen::Init() {
    if (s_Inited) return;

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(
        static_cast<float>(WINDOW::GetWidth()),
        static_cast<float>(WINDOW::GetHeight())
    );
    io.IniFilename = nullptr;
    s_Inited = true;
}

void LoadingScreen::Cleanup() {
    s_Inited = false;
    s_isLoading = false;
    s_phase = Phase::Idle;
}

// 只登记请求，不执行任何加载工作。真正的工作在Tick里逐帧推进，
// 这样当前帧的UI能正常结束，窗口不会进入“未响应”。
void LoadingScreen::RequestSwitch(const string& projectID, bool fromMainMenu) {
    if (s_isLoading) return; // 加载中再次点击一律忽略
    s_targetProjectID = projectID;
    s_fromMainMenu = fromMainMenu;
    s_progress = 0.0f;
    s_isLoading = true;
    s_phase = Phase::Prepare;
    s_phaseStep = 0;
    s_warmupFrames = 0;
    s_warmupProject = nullptr;
}

void LoadingScreen::Abort() {
    MIL::AbortLoad();
    s_isLoading = false;
    s_phase = Phase::Idle;
    s_phaseStep = 0;
    s_warmupFrames = 0;
    s_warmupProject = nullptr;
}

// 完成加载：恢复交互状态并收起加载界面
static void FinishLoading() {
    if (UI::LoadingScreen::s_fromMainMenu) {
        UI::MainMenuPanel::s_isMainMenuPhase = false;
    } else if (INPUTS::s_isEditMode) {
        // 场景内切换（如编辑面板的“切换场景”）成功后，自动关闭编辑面板并恢复鼠标锁定
        INPUTS::s_isEditMode = false;
        INPUTS::SetCursorMode(INPUTS::CursorMode::Captured);
    }
    // 场景模型/灯光/预制体已就绪：启动场景Lua脚本（on_start）
    Scripting::ScriptSystem::StartProject(Projects::Library().Current(), UI::LoadingScreen::s_fromMainMenu);
    UI::LoadingScreen::s_progress = 1.0f;
    UI::LoadingScreen::s_isLoading = false;
    UI::LoadingScreen::s_phase = UI::LoadingScreen::Phase::Idle;
    s_phaseStep = 0;
    s_warmupFrames = 0;
    s_warmupProject = nullptr;
}

void LoadingScreen::Tick() {
    if (!s_isLoading) return;

    try {
        switch (s_phase) {
        case Phase::Prepare: {
            if (!Projects::Library().PrepareProject(s_targetProjectID)) {
                Abort();
                return;
            }
            MIL::BeginLoad();
            s_phase = Phase::Loading;
            s_phaseStep = 0;
            break;
        }
        case Phase::Loading: {
            const bool done = MIL::TickLoad();
            // 进度条只允许前进；收尾阶段（灯光/面板/预制体/预热）占最后5%
            s_progress = std::max(s_progress, MIL::GetLoadProgress());
            if (done) {
                s_progress = std::max(s_progress, 0.95f);
                s_phase = Phase::Finalize;
                s_phaseStep = 0;
            }
            break;
        }
        case Phase::Finalize: {
            // 收尾拆成多帧：灯光/面板更新、相机复位、预制体实例恢复（自定义预制体模型已在加载阶段预加载）
            if (s_phaseStep == 0) {
                MIL::EndLoad();
                s_progress = std::max(s_progress, 0.96f);
                s_phaseStep = 1;
            } else if (s_phaseStep == 1) {
                if (auto* project = Projects::Library().Current()) {
                    Prefabs::ClearInstances();
                    Prefabs::ResetCameraForProject(project->GetProjectInfo().resourcePath, Camera::GetCamera());
                }
                s_progress = std::max(s_progress, 0.965f);
                s_phaseStep = 2;
            } else if (s_phaseStep == 2) {
                if (auto* project = Projects::Library().Current()) {
                    Prefabs::LoadProjectState(project->GetProjectInfo().resourcePath);
                }
                s_progress = std::max(s_progress, 0.97f);
                s_phaseStep = 3;
            } else {
                // 进入预热阶段（仅路径追踪需要；光栅化/混合直接完成）
                s_warmupProject = nullptr;
                RT::PathTracer::ResetPrewarm();
                if (RT_PATH_TRACING) {
                    s_warmupProject = Projects::Library().Current();
                }
                s_warmupFrames = 0;
                s_phaseStep = 0;
                if (s_warmupProject) {
                    s_progress = std::max(s_progress, 0.975f);
                    s_phase = Phase::Warmup;
                } else {
                    FinishLoading();
                }
            }
            break;
        }
        case Phase::Warmup: {
            bool done = false;
            if (!s_warmupProject || s_warmupProject != Projects::Library().Current()) {
                done = true;
            } else if (s_phaseStep == 0) {
                // 1)创建路径追踪计算管线/描述符/图像+NRD实例（几十毫秒）
                RT::PathTracer::PrewarmStep();
                s_progress = std::max(s_progress, 0.98f);
                s_phaseStep = 1;
            } else if (s_phaseStep == 1) {
                // 2)推进预制体实例放置后的动态场景重建（IO线程重建、主线程上传，可跨多帧）
                ++s_warmupFrames;
                if (s_warmupProject->GetGeometryUpdater().TickForLoad() || s_warmupFrames > 1200) {
                    s_progress = std::max(s_progress, 0.985f);
                    s_phaseStep = 2;
                }
            } else if (s_phaseStep == 2) {
                // 3)逐层预热纹理数组缓存（每帧处理一张未缓存贴图），避免首帧整张重建卡顿
                if (!RT::PathTracer::IsReady()) {
                    s_phaseStep = 3;
                } else {
                    const float p = RT::PathTracer::PrewarmTexturesStep(
                        s_warmupProject->GetGeometryUpdater().Geometry());
                    s_progress = std::max(s_progress, 0.985f + 0.014f * std::clamp(p, 0.0f, 1.0f));
                    if (p >= 1.0f) s_phaseStep = 3;
                }
            } else {
                done = true;
            }
            if (done) FinishLoading();
            break;
        }
        case Phase::Idle:
            break;
        }
    } catch (const std::exception& e) {
        std::cerr << "[LoadingScreen] 场景加载失败: " << e.what() << std::endl;
        Abort();
    }
}

namespace {
constexpr ImGuiWindowFlags kOverlayFlags =
    ImGuiWindowFlags_NoTitleBar |
    ImGuiWindowFlags_NoResize |
    ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoScrollbar |
    ImGuiWindowFlags_NoScrollWithMouse |
    ImGuiWindowFlags_NoCollapse |
    ImGuiWindowFlags_NoBackground |
    ImGuiWindowFlags_NoSavedSettings |
    ImGuiWindowFlags_NoFocusOnAppearing |
    ImGuiWindowFlags_NoInputs |
    ImGuiWindowFlags_NoNav;

string PercentageOverlay(float progress) {
    return std::to_string(static_cast<int>(std::clamp(progress, 0.0f, 1.0f) * 100.0f)) + "%";
}
} // namespace

// 场景内切换：整屏纯深色+正中央“加载中”与进度条
void LoadingScreen::RenderFullscreen() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(io.DisplaySize);

    if (ImGui::Begin("##ProjectLoadingScreen", nullptr, kOverlayFlags)) {
        // 这里再画一层不透明深色底，保证加载画面为纯色（不受旧场景残留影响）
        ImGui::GetWindowDrawList()->AddRectFilled(
            ImVec2(0.0f, 0.0f), io.DisplaySize, ImColor(0.08f, 0.08f, 0.09f, 1.0f));

        const ImVec2 center = ImGui::GetMainViewport()->GetCenter();

        const string label = string(ICON_FA_COGS " ") + L("menu.loading")
            + " (" + PercentageOverlay(s_progress) + ")";
        const ImVec2 textSize = ImGui::CalcTextSize(label.c_str());
        const float barWidth = std::min(io.DisplaySize.x * 0.38f, US::S(520.0f));
        const float barHeight = US::S(16.0f);
        const float totalHeight = textSize.y + US::S(24.0f) + barHeight;

        ImGui::SetCursorPos(ImVec2(
            center.x - textSize.x * 0.5f,
            center.y - totalHeight * 0.5f));
        // 加载遮罩背景恒为深色，文字不能跟随主题色（浅色主题下ImGuiCol_Text是近黑色，会陷进深色背景看不见），这里固定用白色
        ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "%s", label.c_str());

        ImGui::SetCursorPos(ImVec2(
            center.x - barWidth * 0.5f,
            center.y - totalHeight * 0.5f + textSize.y + US::S(24.0f)));

        ImGui::ProgressBar(std::clamp(s_progress, 0.0f, 1.0f),
            ImVec2(barWidth, barHeight), "");
    }
    ImGui::End();
}

// 主菜单加载：屏幕底部叠加一条进度条，不拦截鼠标（按钮/卡片依然可点）
void LoadingScreen::RenderMainMenuBar() {
    if (!s_isLoading || !s_fromMainMenu) return;

    ImGuiIO& io = ImGui::GetIO();
    const float barHeight = US::S(96.0f);
    ImGui::SetNextWindowPos(ImVec2(0.0f, io.DisplaySize.y - barHeight));
    ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x, barHeight));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
        ImVec2(US::S(48.0f), US::S(14.0f)));
    if (ImGui::Begin("##MainMenuLoadingBar", nullptr, kOverlayFlags)) {
        const ImVec2 p0 = ImGui::GetWindowPos();
        const ImVec2 p1 = ImVec2(p0.x + io.DisplaySize.x, p0.y + barHeight);
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->AddRectFilled(p0, p1, ImColor(0.06f, 0.06f, 0.07f, 0.96f));
        drawList->AddLine(ImVec2(p0.x, p0.y), ImVec2(p1.x, p0.y),
            ImColor(0.26f, 0.59f, 0.98f, 0.85f), US::S(2.0f));

        const string label = string(ICON_FA_COGS " ") + L("menu.loading")
            + " (" + PercentageOverlay(s_progress) + ")";
        ImGui::TextColored(ImVec4(0.65f, 0.82f, 1.0f, 1.0f), "%s", label.c_str());
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.60f, 0.60f, 0.64f, 1.0f),
            "%s", L("menu.loading_tip").c_str());

        ImGui::ProgressBar(std::clamp(s_progress, 0.0f, 1.0f),
            ImVec2(-1.0f, US::S(16.0f)), "");
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void LoadingScreen::Render(bool /*async_mode*/) {
    RenderFullscreen();
}
} // namespace Cubewright::UI
