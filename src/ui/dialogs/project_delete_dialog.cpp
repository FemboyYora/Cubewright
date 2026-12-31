// src/ui/dialogs/project_delete_dialog.cpp
// 移至回收站确认弹窗：确认后调用Paths::MoveToRecycleBin移走整个场景文件夹，
// 从场景库与主菜单列表移除该场景并给出结果提示。
#include "pch.h"
#include "ui/dialogs/project_delete_dialog.h"
#include "ui/theme.h"
#include "ui/widgets.h"
#include "ui/toast.h"
#include "ui/main_menu/panel.h"
#include "projects/project_library.h"
#include "utils/paths.h"
#include "utils/font_defines.h"
#include "loaders/font.h"

namespace fs = std::filesystem;

namespace Cubewright::UI {

namespace {

constexpr const char* kPopupId = "ProjectDeleteDialog";

bool ActionButton(const char* label, const ImVec2& size, const ImVec4& bg, const ImVec4& hovered, const ImVec4& active) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, bg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hovered);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, active);
    const bool clicked = UI::WrappedButton(label, size);
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
    return clicked;
}

} // namespace

void ProjectDeleteDialog::Open(const string& projectDir, const string& projectName) {
    if (projectDir.empty()) return;
    s_ProjectDir = projectDir;
    s_ProjectName = projectName;
    s_OpenRequested = true;
    INPUTS::s_UiModalOpen = true;
}

void ProjectDeleteDialog::Close() {
    s_OpenRequested = false;
    s_IsShowing = false;
    s_ProjectDir.clear();
    s_ProjectName.clear();
    INPUTS::s_UiModalOpen = false;
}

void ProjectDeleteDialog::Render() {
    if (s_OpenRequested) {
        ImGui::OpenPopup(kPopupId);
        s_OpenRequested = false;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 maxSize(vp->WorkSize.x - US::S(40.0f), vp->WorkSize.y - US::S(40.0f));
    // 文案随语言变化（英文长句会换行多行）：先按最终宽度测量正文换行高度，
    // 再据此计算弹窗高度，避免正文/提示与底栏按钮重叠；按钮宽度按标签实际宽度计算。
    const float pad = US::S(30.0f);
    const string displayName = s_ProjectName.empty() ? L("menu.unknown") : s_ProjectName;
    const string confirmText = LF("delete_project.confirm", displayName);
    const string hintText = L("delete_project.hint");
    const float popupW = std::min(US::S(640.0f), maxSize.x);
    const float wrapW = std::max(1.0f, popupW - pad * 2.0f);
    const float textTop = US::S(92.0f);
    const float lineGap = US::S(4.0f);
    const float textH = ImGui::CalcTextSize(confirmText.c_str(), nullptr, false, wrapW).y
                      + lineGap
                      + ImGui::CalcTextSize(hintText.c_str(), nullptr, false, wrapW).y;
    const float btnH = US::S(44.0f);
    const float bottomPad = US::S(24.0f);
    const float textBtnGap = US::S(24.0f);
    const float neededH = textTop + textH + textBtnGap + btnH + bottomPad;
    const ImVec2 windowSize(popupW, std::min(std::max(US::S(270.0f), neededH), maxSize.y));
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(windowSize, ImGuiCond_Always);

    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, Theme::ModalDimBg());
    ImVec4 popupBg = Theme::PopupBg();
    popupBg.w = 0.0f;
    ImGui::PushStyleColor(ImGuiCol_PopupBg, popupBg);

    const bool opened = ImGui::BeginPopupModal(kPopupId, nullptr,
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);

    if (opened) {
        s_IsShowing = true;
        const ImVec2 pmin = ImGui::GetWindowPos();
        const ImVec2 psize = ImGui::GetWindowSize();
        const float W = psize.x, H = psize.y;
        ImDrawList* dl = ImGui::GetWindowDrawList();

        const float rounding = US::S(16.0f);
        dl->AddRectFilled(pmin, ImVec2(pmin.x + W, pmin.y + H), Theme::DialogBg(), rounding);
        dl->AddRect(pmin, ImVec2(pmin.x + W, pmin.y + H), ImGui::GetColorU32(Theme::Separator()), rounding, 0, US::S(1.0f));

        // 标题
        ImGui::SetCursorPos(ImVec2(pad, US::S(22.0f)));
        {
            ImFont* headerFont = FL::GetHeaderFont();
            if (headerFont) ImGui::PushFont(headerFont, 0.0f);
            ImGui::TextColored(Theme::ButtonDangerHovered(), "%s", ICON_FA_TRASH);
            ImGui::SameLine(0, US::S(10.0f));
            ImGui::TextColored(Theme::Text(), "%s", L("delete_project.title").c_str());
            if (headerFont) ImGui::PopFont();
        }
        ImGui::SetCursorPos(ImVec2(pad, US::S(70.0f)));
        ImGui::Separator();

        // 确认文案（场景名称为空白时使用“未知”）
        ImGui::SetCursorPos(ImVec2(pad, textTop));
        ImGui::PushTextWrapPos(W - pad);
        ImGui::TextColored(Theme::Text(), "%s", confirmText.c_str());
        ImGui::Dummy(ImVec2(0.0f, lineGap));
        ImGui::TextColored(Theme::TextFaint(), "%s", hintText.c_str());
        ImGui::PopTextWrapPos();

        // 底栏按钮：取消 / 移至回收站（按钮宽度按标签自适应，避免英文标签换行裁切）
        const float btnY = H - bottomPad - btnH;
        const string trashLabel = string(ICON_FA_TRASH " ") + L("delete_project.confirm_btn");
        const float trashW = std::max(US::S(180.0f), ImGui::CalcTextSize(trashLabel.c_str()).x + US::S(44.0f));
        const float cancelW = std::max(US::S(120.0f), ImGui::CalcTextSize(L("delete_project.cancel").c_str()).x + US::S(44.0f));
        const float gap = US::S(12.0f);
        const float trashX = W - pad - trashW;
        const float cancelX = trashX - gap - cancelW;

        ImGui::SetCursorPos(ImVec2(cancelX, btnY));
        if (ActionButton(L("delete_project.cancel").c_str(), ImVec2(cancelW, btnH),
                         Theme::Button(), Theme::ButtonHovered(), Theme::ButtonActive())) {
            Close();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetCursorPos(ImVec2(trashX, btnY));
        if (ActionButton(trashLabel.c_str(), ImVec2(trashW, btnH),
                         Theme::ButtonDanger(), Theme::ButtonDangerHovered(), Theme::ButtonDangerActive())) {
            const string projectDir = s_ProjectDir;
            const bool ok = Paths::MoveToRecycleBin(projectDir);
            if (ok) {
                Projects::Library().RemoveProjectByDir(projectDir);
                MainMenuPanel::RefreshProjectList();
                UI::Toast::Show(L("delete_project.success"));
                std::cout << "[MainMenu] 场景已移至回收站: " << projectDir << std::endl;
            } else {
                std::cerr << "[MainMenu] 场景移至回收站失败: " << projectDir << std::endl;
                UI::Toast::Show(L("delete_project.failed"), true);
            }
            Close();
            ImGui::CloseCurrentPopup();
        }

        if (!ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            Close();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else if (s_IsShowing) {
        // 被外部关闭：同步状态
        s_IsShowing = false;
        s_ProjectDir.clear();
        s_ProjectName.clear();
        INPUTS::s_UiModalOpen = false;
    }
    ImGui::PopStyleColor(2);
}

} // namespace Cubewright::UI
