// src/ui/main_menu/menubar.cpp
// 主菜单顶栏：文件/帮助菜单（新建、打开、保存、退出、设置、关于等）。
#include "pch.h"
#include "ui/panels/unsaved_dialog.h"
#include "ui/main_menu/menubar.h"
#include "ui/settings/window.h"
#include "ui/about_window.h"
#include "ui/dialogs/new_scene_dialog.h"
#include "ui/main_menu/panel.h"
#include "ui/ui_system.h"
#include "ui/toast.h"
#include "scenes/scene_importer.h"
#include "scenes/scene_library.h"
#include "utils/defines.h"
#include "utils/font_defines.h"
#include "utils/string_conv.h"

#ifdef _WIN32
#include <commdlg.h>
#endif

namespace Cubewright::UI::MainMenu {

namespace {

// 系统文件选择对话框：选择.cwscene场景交换清单；返回UTF-8路径
bool PickCwsceneFile(string& outPath) {
#ifdef _WIN32
    wchar_t buf[1024] = L"";
    const std::wstring title = StringConvertor::U8_to_Wstring(L("import_scene.choose_title"));
    const std::wstring label = StringConvertor::U8_to_Wstring(L("import_scene.filter"));
    std::wstring filter;
    filter += label + L" (*.cwscene)";
    filter.push_back(L'\0');
    filter += L"*.cwscene";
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
            if (ImGui::MenuItem(L("menu.new_scene").c_str())) {
                NewSceneDialog::Open();
            }
            if (ImGui::MenuItem(L("menu.import_scene").c_str())) {
                string picked;
                if (PickCwsceneFile(picked)) {
                    Scenes::SceneImportResult res;
                    string err;
                    if (Scenes::ImportScenePackage(picked, SCENE_CONF_PATH, res, err)) {
                        // 重新扫描场景库（新增场景目录），刷新主菜单列表并选中新场景
                        Scenes::Library().Load(SCENE_CONF_PATH);
                        MainMenuPanel::RefreshSceneList(res.sceneId);
                        UI::Toast::Show(L("import_scene.success"));
                    } else {
                        std::cerr << "[SceneImport] 导入场景失败: " << err << std::endl;
                        UI::Toast::Show(err.empty() ? L("import_scene.failed") : err, true);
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
