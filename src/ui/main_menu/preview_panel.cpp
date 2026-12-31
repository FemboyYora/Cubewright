// src/ui/main_menu/preview_panel.cpp
// 主菜单-场景预览区：展示当前选中场景的预览图并提供加载场景按钮。
#include "pch.h"
#include "graphics/vk.h"
#include "ui/widgets.h"
#include "ui/screens/loading.h"
#include "ui/main_menu/preview_panel.h"
#include "ui/main_menu/panel.h"
#include "utils/font_defines.h"
#include "ui/theme.h"
#include "loaders/font.h"
#include "loaders/texture.h"
#include "projects/project_library.h"
#include "ui/panels/unsaved_dialog.h"
#include "ui/dialogs/new_project_dialog.h"
#include "ui/dialogs/project_delete_dialog.h"
#include "utils/paths.h"

using MainMenuPanel = Cubewright::UI::MainMenuPanel;


namespace Cubewright::UI::MainMenu {

void PreviewPanel::Render() {
    // 右侧预览区域：与场景选择面板同高同起始位置
    const float panelHeight = ImGui::GetWindowHeight() * (1.0f - PANEL_TOP_RATIO) - US::S(80.0f);
    ImGui::BeginChild("PreviewPanel",
        ImVec2(
            ImGui::GetWindowWidth() * PREVIEW_WIDTH_RATIO,
            panelHeight
        ), true
    );

    // 当前选中的场景（未选择时为nullptr）
    const bool hasSelection =
        m_selectedProject >= 0 && m_selectedProject < static_cast<int>(m_projectList.size());
    const ProjectItem* selected = hasSelection ? &m_projectList[m_selectedProject] : nullptr;

    // =====标题行：左侧标题，右侧主操作按钮=====
    const ImVec2 headerPos = ImGui::GetCursorPos();
    const float headerWidth = ImGui::GetContentRegionAvail().x;
    const ImVec2 loadButtonSize(US::S(200.0f), US::S(48.0f));
    const float titleLineHeight = ImGui::GetTextLineHeight();
    const float headerHeight = selected ? loadButtonSize.y : titleLineHeight;
    const float titleOffsetY = selected
        ? std::max(0.0f, (loadButtonSize.y - titleLineHeight) * 0.5f)
        : 0.0f;

    // 标题在标题行内垂直居中
    ImGui::SetCursorPos(ImVec2(headerPos.x, headerPos.y + titleOffsetY));
    ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.00f), (string(ICON_FA_EYE " ") + L("menu.project_preview")).c_str());

    // “加载场景”主按钮：仅选中场景后显示，固定在标题行右侧
    if (selected) {
        string selectedProjectID;
        for (const auto& [id, projectPtr] : Projects::Library().All()) {
            if (projectPtr->GetProjectInfo().resourcePath == selected->path) {
                selectedProjectID = id;
                break;
            }
        }

        const bool loading = LoadingScreen::s_isLoading;
        const bool loadingSelected = loading && selectedProjectID == LoadingScreen::s_targetProjectID;
        const bool loadingOther = loading && !loadingSelected;
        ImGui::SetCursorPos(ImVec2(headerPos.x + headerWidth - loadButtonSize.x, headerPos.y));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
        if (loadingOther) {
            // 正在加载另一个场景：保留“加载场景”文案，但置灰并显示禁止光标。
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.28f, 0.28f, 0.30f, 0.95f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.30f, 0.30f, 0.32f, 0.95f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.28f, 0.28f, 0.30f, 0.95f));
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.19f, 0.49f, 0.89f, 0.95f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.59f, 0.98f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.14f, 0.39f, 0.76f, 1.0f));
        }

        // 加载期间始终禁用点击；仍可切换场景卡片及操作主菜单的其他按钮。
        ImGui::BeginDisabled(loading);
        const string buttonLabel = loadingSelected
            ? (string(ICON_FA_COGS " ") + L("menu.loading"))
            : (string(ICON_FA_PLAY " ") + L("menu.load_project"));
        if (UI::WrappedButton(buttonLabel.c_str(), loadButtonSize)) {
            if (!selectedProjectID.empty()) {
                // 只登记请求，实际加载在主循环逐帧推进，UI不会卡死。
                UnsavedDialog::RequestSwitch(selectedProjectID, true);
            } else {
                std::cerr << "未找到匹配的场景ID: " << selected->path << std::endl;
            }
        }
        ImGui::EndDisabled();

        // 禁用状态下IsItemHovered默认返回false，需要显式允许。
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            if (loadingOther) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
                ImGui::SetTooltip("%s", L("menu.loading_tip").c_str());
            } else if (loadingSelected) {
                ImGui::SetTooltip("%s", L("menu.loading_tip").c_str());
            } else {
                ImGui::SetTooltip(L("menu.load_project_tip").c_str(), DisplayText(selected->name).c_str());
            }
        }

        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar();
    }

    // 标题行之后的分隔线
    ImGui::SetCursorPosY(headerPos.y + headerHeight);
    ImGui::Separator();
    ImGui::Spacing();

    if (selected) {
        const auto& project = *selected;

        // =====左右两栏：左侧预览图(约42%)，右侧文字信息=====
        const float totalW = ImGui::GetContentRegionAvail().x;
        const float contentH = ImGui::GetContentRegionAvail().y;
        const float imageColW = totalW * 0.42f;
        const float infoColW = totalW - imageColW - ImGui::GetStyle().ItemSpacing.x;

        // ----------左栏：预览图----------
        ImGui::BeginChild("PreviewImageCol", ImVec2(imageColW, contentH), false,
            ImGuiWindowFlags_NoScrollbar);
        {
            // 预览图尺寸：受本栏宽高双重约束，居中显示
            float availW = ImGui::GetContentRegionAvail().x;
            float availH = ImGui::GetContentRegionAvail().y;
            float previewSize = std::min(availW * 0.92f, availH * 0.92f);
            ImGui::SetCursorPosX((availW - previewSize) * 0.5f);
            ImGui::SetCursorPosY((availH - previewSize) * 0.5f);

            ImVec2 p = ImGui::GetCursorScreenPos();
            const float pBorder = US::S(5.0f);
            ImDrawList* draw_list = ImGui::GetWindowDrawList();
            const bool hasPreview = project.preview && project.preview->State.load() == Texture::LoadState::Ready;
            if (hasPreview) {
                const uint64_t texID = VK::GetImGuiTextureId(project.preview->ID.load());
                ImTextureID imguiTexID = reinterpret_cast<ImTextureID>(static_cast<uintptr_t>(texID));
                // 预览图边框
                draw_list->AddRectFilled(
                    ImVec2(p.x - pBorder, p.y - pBorder),
                    ImVec2(p.x + previewSize + pBorder, p.y + previewSize + pBorder),
                    Theme::PreviewFrame()
                );
                ImGui::Image(imguiTexID, ImVec2(previewSize, previewSize));
            } else {
                // 无预览图：纯色背景+居中的图片占位图标；提交同尺寸Dummy占位，避免SetCursorPos超出子窗口边界触发ImGui断言
                UI::DrawImagePlaceholder(draw_list, p, ImVec2(p.x + previewSize, p.y + previewSize), 0.0f, 0.34f);
                ImGui::Dummy(ImVec2(previewSize, previewSize));
            }
        }
        ImGui::EndChild();

        ImGui::SameLine();

        // ----------右栏：文字信息----------
        ImGui::BeginChild("PreviewInfoCol", ImVec2(infoColW, contentH), false,
            ImGuiWindowFlags_None);
        {
            // 信息行之间稍微收紧，给标题行里的按钮留出足够的空间
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, US::S(15.0f, 8.0f));

            // 场景名称（空白时显示“未知”）
            ImGui::TextColored(Theme::Text(), L("menu.project_name").c_str());
            ImGui::SameLine();
            ImGui::TextWrapped("%s", DisplayText(project.name).c_str());

            // 作者（空白时显示“未知”）
            ImGui::TextColored(Theme::Text(), L("menu.author").c_str());
            ImGui::SameLine();
            ImGui::TextWrapped("%s", DisplayText(project.author).c_str());

            // 描述（空白时显示“暂无描述”）
            ImGui::TextColored(Theme::Text(), L("menu.description").c_str());
            ImGui::SameLine();
            ImGui::TextWrapped("%s", DisplayDescription(project.description).c_str());

            // 留白分隔：用一行空白将上方文字信息与下方操作按钮拉开距离
            ImGui::Dummy(US::S(0.0f, ImGui::GetTextLineHeight() + US::S(4.0f)));
            {
                const string openLabel = string(ICON_FA_FOLDER_OPEN " ") + L("menu.open_folder_btn");
                // 按钮宽度按文字实际宽度自适应，避免英文 “Open Folder” 换行后被按钮高度裁切；上限为可用列宽
                const float availW = std::max(US::S(96.0f), ImGui::GetContentRegionAvail().x);
                const float textW = ImGui::CalcTextSize(openLabel.c_str()).x;
                const float btnW = std::min(std::max(US::S(200.0f), textW + US::S(40.0f)), availW);
                const ImVec2 openBtnSize(btnW, US::S(44.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
                ImGui::PushStyleColor(ImGuiCol_Button, Theme::Button());
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonHovered());
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonActive());
                if (UI::WrappedButton(openLabel.c_str(), openBtnSize)) {
                    if (!Paths::OpenDirectory(project.path)) {
                        std::cerr << "无法打开场景文件夹: " << project.path << std::endl;
                    }
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", project.path.c_str());
                }
                ImGui::PopStyleColor(3);
                ImGui::PopStyleVar();
            }

            // 编辑场景信息 / 移至回收站
            ImGui::Dummy(US::S(0.0f, 4.0f));
            {
                const float rowW = ImGui::GetContentRegionAvail().x;
                const float btnGap = US::S(10.0f);
                const float editW = std::max(US::S(96.0f), rowW * 0.38f);
                const float trashW = std::max(US::S(120.0f), rowW - btnGap - editW);
                const float btnH = US::S(44.0f);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));

                ImGui::PushStyleColor(ImGuiCol_Button, Theme::Button());
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonHovered());
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonActive());
                const string editLabel = string(ICON_FA_EDIT " ") + L("menu.edit_project");
                if (UI::WrappedButton(editLabel.c_str(), ImVec2(editW, btnH))) {
                    NewProjectDialog::OpenEdit(project.path);
                }
                ImGui::PopStyleColor(3);

                ImGui::SameLine(0, btnGap);

                ImGui::PushStyleColor(ImGuiCol_Button, Theme::ButtonDanger());
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonDangerHovered());
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonDangerActive());
                const string trashLabel = string(ICON_FA_TRASH " ") + L("menu.move_to_trash");
                if (UI::WrappedButton(trashLabel.c_str(), ImVec2(trashW, btnH))) {
                    ProjectDeleteDialog::Open(project.path, DisplayText(project.name));
                }
                ImGui::PopStyleColor(3);

                ImGui::PopStyleVar();
            }

            ImGui::PopStyleVar();
        }
        ImGui::EndChild();
    } else {
        // 未选择场景时的提示
        ImGui::SetCursorPosY(ImGui::GetWindowHeight() * 0.4f);
        ImGui::SetCursorPosX((ImGui::GetWindowWidth() - US::S(300.0f)) * 0.5f);
        ImGui::TextColored(Theme::TextFaint(), L("menu.select_project_hint").c_str());
    }
    ImGui::EndChild();
}
} // namespace Cubewright::UI::MainMenu
