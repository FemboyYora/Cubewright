// src/ui/main_menu/bottombar.cpp
// 主菜单底栏：设置入口按钮与引擎/Vulkan 版本信息显示。
#include "pch.h"
#include "graphics/vk.h"
#include "ui/widgets.h"
#include "ui/main_menu/bottombar.h" 
#include "loaders/font.h"
#include "utils/font_defines.h"
#include "ui/theme.h"

namespace Cubewright { extern const char* APPLICATION_VERSION; }

namespace Cubewright::UI::MainMenu {

void Bottombar::Render() {
    // 底部栏
    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - US::S(60.0f));
    ImGui::BeginChild("BottomBar", ImVec2(
        ImGui::GetWindowWidth(), US::S(40.0f)), true,
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoBackground
    );
    
    // 左侧：设置按钮
    ImGui::SetCursorPosX(US::S(40.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, US::S(10.0f, 8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, Theme::Button());
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonHovered());
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonActive());
    
    if (UI::WrappedButton((string(ICON_FA_GEAR " ") + L("menu.settings")).c_str(), US::S(120.0f, 35.0f))) {
        // 打开设置窗口
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);
    
    // 右侧：版本信息
    ImGui::SameLine(ImGui::GetWindowWidth() - US::S(280.0f));
    const string versionText = LF("menu.version",
        Cubewright::APPLICATION_VERSION,
        string(VK::VersionString()));
    ImGui::Text("%s", versionText.c_str());
    
    ImGui::EndChild();
}
}   // namespace Cubewright::UI::MainMenu
