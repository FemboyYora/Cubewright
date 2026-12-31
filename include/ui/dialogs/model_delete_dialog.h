// include/ui/dialogs/model_delete_dialog.h
// “移至回收站”确认弹窗：编辑面板-模型详情（未加载状态）点击“移至回收站”后弹出；
// 确认后从场景文件models[]移除该模型条目，并把对应的模型文件夹移入系统回收站。
#pragma once

namespace Cubewright::UI {

class ModelDeleteDialog {
public:
    // 请求打开确认弹窗（projectDir为当前场景目录，modelId为场景存档中的模型id，modelName用于显示）
    static void Open(const string& projectDir, const string& modelId, const string& modelName);
    // 每帧渲染（场景内UI阶段调用）
    static void Render();

private:
    static void Close();

    inline static bool s_OpenRequested = false;
    inline static bool s_IsShowing = false;
    inline static string s_ProjectDir;
    inline static string s_ModelId;
    inline static string s_ModelName;
};

} // namespace Cubewright::UI
