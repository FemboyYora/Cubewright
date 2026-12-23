// src/ui/main_menu/menubar.cpp
// 主菜单顶栏：文件/帮助菜单（新建、打开、保存、退出、设置、关于等）。
#include "pch.h"
#include "ui/panels/unsaved_dialog.h"
#include "ui/main_menu/menubar.h"
#include "ui/settings/window.h"
#include "ui/about_window.h"
#include "utils/font_defines.h"

namespace Cubewright::UI::MainMenu {

void Menubar::Render() {

    // 增加菜单栏高度
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, US::S(15.0f, 8.0f));
    // ItemSpacing同时决定下拉菜单项悬停底纹的左右/上下扩展量（Selectable向四周扩展0.5×spacing）：
    // 加大到(34, 12)让“字符底纹”不再紧贴文字边缘，同时各项之间留出更舒适的间距。
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, US::S(34.0f, 12.0f));
    
    if (ImGui::BeginMainMenuBar()) {
        // 菜单栏高度补偿
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + US::S(5.0f));
        
        if (ImGui::BeginMenu(L("menu.file").c_str())) {
            ImGui::MenuItem(L("menu.new_scene").c_str(), nullptr, nullptr, false);
            ImGui::MenuItem(L("menu.open_scene").c_str(), nullptr, nullptr, false);
            ImGui::Separator();
            ImGui::MenuItem(L("menu.new_save").c_str(), nullptr, nullptr, false);
            ImGui::MenuItem(L("menu.open_save").c_str(), nullptr, nullptr, false);
            ImGui::Separator();
            if (ImGui::MenuItem(L("menu.exit").c_str(), "Alt+F4")) {
                UnsavedDialog::RequestQuit();
            }
            ImGui::EndMenu();
        }
        // 右侧菜单
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - US::S(200.0f));
        if (ImGui::BeginMenu(L("menu.help").c_str())) {
            if (ImGui::MenuItem((string(ICON_FA_GEAR " ") + L("menu.settings")).c_str())) {
                SettingsWindow::Open();
            }
            ImGui::Separator();
            if (ImGui::MenuItem(L("menu.about").c_str())) {
                AboutWindow::Open(); // 打开独立的“关于Cubewright”窗口（内容与 设置-关于 一致）
            }
            ImGui::EndMenu();
        }
        ImGui::EndMainMenuBar();
    }
    ImGui::PopStyleVar(2);
}
}   // namespace Cubewright::UI::MainMenu
