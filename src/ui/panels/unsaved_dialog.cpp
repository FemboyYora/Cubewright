// src/ui/panels/unsaved_dialog.cpp
// 未保存改动提示弹窗：切换/退出场景或退出程序时询问是否保存、放弃或取消。
#include "pch.h"
#include "ui/panels/unsaved_dialog.h"
#include "ui/screens/loading.h"
#include "ui/main_menu/panel.h"
#include "prefabs/preset_registry.h"
#include "projects/project_library.h"
#include "ui/widgets.h"

namespace Cubewright::UI {

namespace UnsavedDialog {
static Action s_Action = Action::None;
static std::string s_ProjectID;
static bool s_FromMainMenu = false;
static bool s_Pending = false;   // 有请求，等待在ImGui帧内打开popup
static bool s_Opened = false;    // popup已打开（避免重复OpenPopup）

bool IsOpen() { return s_Pending || s_Opened; }

// 弹窗标题（同时作为ImGui popup ID），走语言键
// 每次求值语言键，避免运行时切换语言后标题仍是首次缓存值
static string Title() { return L("dialog.unsaved_title"); }

static void Open(Action action, const std::string& projectID) {
    s_Action = action;
    s_ProjectID = projectID;
    s_Pending = true;
    s_Opened = false;
    // 不在这里调用ImGui::OpenPopup：调用点可能不在ImGui帧内
    // （例如主循环的窗口关闭检测），会导致popup关联错误窗口、永远打不开并卡住输入。
    // 统一在Render()的帧内打开。
}

static void Close() {
    s_Action = Action::None;
    s_ProjectID.clear();
    s_Pending = false;
    s_Opened = false;
}

// discardChanges=true表示用户选“否”（放弃更改），清除dirty避免退出/切换被再次拦截
static void ExecuteAction(bool discardChanges = false) {
    const Action action = s_Action;
    const string projectID = s_ProjectID;
    const bool fromMenu = s_FromMainMenu;
    Close(); // 先清状态，避免后续操作被残留modal阻塞
    if (discardChanges) Prefabs::MarkProjectDirty(false);
    switch (action) {
        case Action::Quit:
            glfwSetWindowShouldClose(WINDOW::GetWindow(), true);
            break;
        case Action::SwitchProject:
            if (!projectID.empty()) LoadingScreen::RequestSwitch(projectID, fromMenu);
            break;
        case Action::BackToMenu:
            INPUTS::s_isProjectPaused = false;
            INPUTS::s_isEditMode = false;
            INPUTS::s_isPresetVsble = false;
            MainMenuPanel::s_isMainMenuPhase = true;
            INPUTS::SetCursorMode(INPUTS::CursorMode::Normal);
            break;
        default: break;
    }
}

void RequestQuit() {
    if (Prefabs::IsProjectDirty()) Open(Action::Quit, "");
    else glfwSetWindowShouldClose(WINDOW::GetWindow(), true);
}

void RequestSwitch(const std::string& projectID, bool fromMainMenu) {
    s_FromMainMenu = fromMainMenu;
    if (Prefabs::IsProjectDirty()) Open(Action::SwitchProject, projectID);
    else LoadingScreen::RequestSwitch(projectID, fromMainMenu);
}

void RequestBackToMenu() {
    if (Prefabs::IsProjectDirty()) Open(Action::BackToMenu, "");
    else {
        INPUTS::s_isProjectPaused = false;
        INPUTS::s_isEditMode = false;
        INPUTS::s_isPresetVsble = false;
        MainMenuPanel::s_isMainMenuPhase = true;
        INPUTS::SetCursorMode(INPUTS::CursorMode::Normal);
    }
}

void OnWindowCloseRequest() {
    if (!Prefabs::IsProjectDirty() || s_Pending) return;
    glfwSetWindowShouldClose(WINDOW::GetWindow(), false);
    Open(Action::Quit, "");
}

void Render() {
    // 在ImGui帧内打开popup（关键：避免帧外OpenPopup导致modal卡死）
    if (s_Pending && !s_Opened) {
        ImGui::OpenPopup(Title().c_str());
        s_Opened = true;
    }
    if (!s_Opened) return;

    // 中英文文案宽度差异较大：弹窗宽度适当放宽，正文按可用宽度自动换行，
    // 窗口高度再按换行后的文本高度计算，避免英文长句被右边界裁切。
    const string msg = L("dialog.unsaved_msg");
    const string warn = L("dialog.unsaved_warn");
    const float btnH = US::S(50.0f);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float popupW = US::S(620.0f);
    const float wrapW = std::max(1.0f, popupW - style.WindowPadding.x * 2.0f);
    const float msgH = ImGui::CalcTextSize(msg.c_str(), nullptr, false, wrapW).y;
    const float warnH = ImGui::CalcTextSize(warn.c_str(), nullptr, false, wrapW).y;
    const float popupH = std::max(US::S(240.0f),
        ImGui::GetFrameHeight() + style.WindowPadding.y * 2.0f + msgH + warnH + btnH
        + style.ItemSpacing.y * 4.0f + US::S(18.0f));
    ImGui::SetNextWindowSize(ImVec2(popupW, popupH), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    // p_open传NULL：关闭状态完全由我们自己管理
    if (!ImGui::BeginPopupModal(Title().c_str(), NULL,
            ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        return;
    }

    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextWrapped("%s", msg.c_str());
    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "%s", warn.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const float btnW = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2) / 3.0f;
    const ImVec2 btnSize(btnW, US::S(50.0f));

    if (WrappedButton(L("dialog.yes").c_str(), btnSize)) {
        auto* project = Projects::Library().Current();
        if (project) Prefabs::SaveProjectState(project->GetProjectInfo().resourcePath);
        ImGui::CloseCurrentPopup();
        ExecuteAction();
    }
    ImGui::SameLine();
    if (WrappedButton(L("dialog.no").c_str(), btnSize)) {
        ImGui::CloseCurrentPopup();
        ExecuteAction(true); // 用户明确放弃更改，清除dirty
    }
    ImGui::SameLine();
    if (WrappedButton(L("dialog.cancel").c_str(), btnSize)) {
        ImGui::CloseCurrentPopup();
        Close();
    }

    ImGui::EndPopup();
}

} // namespace UnsavedDialog
} // namespace Cubewright::UI
