// include/ui/main_menu/panel.h
#pragma once
#include "resources/fwd.h"
#include "ui/main_menu/base.h"

namespace Cubewright::UI {

class MainMenuPanel : public MainMenu::MainMenuBase {
public:
    static void Init();
    static void Render();
    // 重新扫描项目列表与预览图（新建/导入项目后刷新）；selectProjectID非空时选中对应目录名的项目
    static void RefreshProjectList(const string& selectProjectID = "");
    // 项目根目录变更后请求重新扫描（若当前在游玩中则延迟到回到主菜单时执行）
    static void RequestProjectsReload();
    
    // 界面状态
    inline static bool s_isMainMenuPhase = true;
    
private:
    static void LoadProjectPreviews();
    static void LoadProjectlistFrom();
};

} // namespace Cubewright::UI
using MainMenuPanel = Cubewright::UI::MainMenuPanel;
