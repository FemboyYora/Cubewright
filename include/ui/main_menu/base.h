// include/ui/main_menu/base.h
#pragma once
#include "projects/project_info.h"

namespace Cubewright::UI::MainMenu {

class MainMenuBase {
protected:
    // 使用与现有代码兼容的ProjectItem定义
    struct ProjectItem {
        string name, description, path, author, previewImage;
        std::shared_ptr<Texture> preview;
    };
    
    inline static std::vector<ProjectItem> m_projectList = {};
    inline static int m_selectedProject = -1;
    inline static string m_greeting = "";

    // 主菜单显示文本：名称/作者为空白时显示“未知”，描述为空白时显示“暂无描述”（文案来自语言文件）
    static string DisplayText(const string& value);
    static string DisplayDescription(const string& value);
    
    // 调整卡片尺寸和间距
    static constexpr float CARD_WIDTH = 200.0f;
    static constexpr float CARD_HEIGHT = 160.0f;
    static constexpr float CARD_SPACING_X = 20.0f;
    static constexpr float CARD_SPACING_Y = 5.0f;

    // 窗口尺寸和间距
    static constexpr float SELECTION_WIDTH_RATIO = 0.36f;
    static constexpr float PREVIEW_WIDTH_RATIO = 0.56f;
    static constexpr float WINDOW_SPACING = 30.0f;
    static constexpr float PANEL_TOP_RATIO = 0.26f;
};
}
using MainMenuBase = Cubewright::UI::MainMenu::MainMenuBase;
