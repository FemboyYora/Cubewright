// include/ui/main_menu/panel.h
#pragma once
#include "resources/fwd.h"
#include "ui/main_menu/base.h"

namespace Cubewright::UI {

class MainMenuPanel : public MainMenu::MainMenuBase {
public:
    static void Init();
    static void Render();
    // 重新扫描场景列表与预览图（新建场景后刷新）；selectSceneID非空时选中对应目录名的场景
    static void RefreshSceneList(const string& selectSceneID = "");
    
    // 界面状态
    inline static bool s_isMainMenuPhase = true;
    
private:
    static void LoadScenePreviews();
    static void LoadScenelistFrom();
};

} // namespace Cubewright::UI
using MainMenuPanel = Cubewright::UI::MainMenuPanel;
