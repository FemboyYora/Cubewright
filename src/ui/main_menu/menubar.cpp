// src/ui/main_menu/menubar.cpp
// 主菜单顶栏：文件/帮助菜单（新建、打开、保存、退出、设置、关于等）。
#include "pch.h"
#include "ui/panels/unsaved_dialog.h"
#include "ui/main_menu/menubar.h"
#include "ui/settings/window.h"
#include "ui/about_window.h"
#include "ui/dialogs/new_project_dialog.h"
#include "ui/main_menu/panel.h"
#include "ui/ui_system.h"
#include "ui/toast.h"
#include "projects/project_importer.h"
#include "projects/project_library.h"
#include "utils/defines.h"
#include "utils/font_defines.h"
#include "utils/string_conv.h"

#ifdef _WIN32
#include <commdlg.h>
#endif

namespace Cubewright::UI::MainMenu {

namespace {

// 系统文件选择对话框：选择.cwproj项目文件；返回UTF-8路径
bool PickCwprojFile(string& outPath) {
#ifdef _WIN32
    wchar_t buf[1024] = L"";
    const std::wstring title = StringConvertor::U8_to_Wstring(L("import_project.choose_title"));
    const std::wstring label = StringConvertor::U8_to_Wstring(L("import_project.filter"));
    std::wstring filter;
    filter += label + L" (*.cwproj)";
    filter.push_back(L'\0');
    filter += L"*.cwproj";
    filter.push_back(L'\0');
    filter += L"*.*";
    filter.push_back(L'\0');

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(buf));
    ofn.lpstrTitle = title.c_str();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn)) return false;
    outPath = StringConvertor::Wstring_to_U8(buf);
    return !outPath.empty();
#else
    (void)outPath;
    return false;
#endif
}

} // namespace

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
            if (ImGui::MenuItem(L("menu.new_project").c_str())) {
                NewProjectDialog::Open();
            }
            if (ImGui::MenuItem(L("menu.import_project").c_str())) {
                string picked;
                if (PickCwprojFile(picked)) {
                    Projects::ProjectImportResult res;
                    string err;
                    if (Projects::ImportProjectPackage(picked, PROJECT_DIR, res, err)) {
                        // 重新扫描项目库（新增项目目录），刷新主菜单列表并选中新项目
                        Projects::Library().Load(PROJECT_DIR);
                        MainMenuPanel::RefreshProjectList(res.projectId);
                        UI::Toast::Show(L("import_project.success"));
                    } else {
                        std::cerr << "[ProjectImport] 导入项目失败: " << err << std::endl;
                        UI::Toast::Show(err.empty() ? L("import_project.failed") : err, true);
                    }
                }
            }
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
