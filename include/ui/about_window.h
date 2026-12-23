// include/ui/about_window.h
// “关于Cubewright”独立窗口（主菜单-菜单栏-帮助-关于Cubewright）。
// 与 设置-关于 共用AboutSection内容，但作为独立Modal窗口显示，不进入设置面板。
#pragma once

namespace Cubewright::UI {

class AboutWindow {
public:
    // 请求打开（下一帧弹出）
    static void Open();
    // 关闭
    static void Close();
    // 是否正在显示
    static bool IsOpen();

    // 每帧调用（主菜单与场景内UI渲染阶段）：自管理Modal的打开/关闭
    static void Render();

private:
    static void DrawBackground(ImVec2 p_min, ImVec2 p_max, float rounding);
    static void DrawHeader();

    inline static bool s_OpenRequested = false;
    inline static bool s_IsShowing = false;
    inline static ImVec2 m_WindowSize = ImVec2(0, 0);
};

} // namespace Cubewright::UI
