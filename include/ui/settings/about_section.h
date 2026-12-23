// include/ui/settings/about_section.h
#pragma once

namespace Cubewright::UI {
class SettingPanel;

// “关于”页内容：设置-关于 选项卡与 主菜单-帮助-关于Cubewright独立窗口共用同一实现。
class AboutSection {
public:
    static void Render();
};
} // namespace Cubewright::UI
