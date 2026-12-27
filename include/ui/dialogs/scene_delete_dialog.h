// include/ui/dialogs/scene_delete_dialog.h
// “移至回收站”确认弹窗：主菜单场景预览面板点击“移至回收站”后弹出，确认后把整个场景文件夹移入系统回收站。
#pragma once

namespace Cubewright::UI {

class SceneDeleteDialog {
public:
    // 请求打开确认弹窗（sceneDir为场景目录，sceneName为用于显示的场景名）
    static void Open(const string& sceneDir, const string& sceneName);
    // 每帧渲染（主菜单阶段调用）
    static void Render();

private:
    static void Close();

    inline static bool s_OpenRequested = false;
    inline static bool s_IsShowing = false;
    inline static string s_SceneDir;
    inline static string s_SceneName;
};

} // namespace Cubewright::UI
