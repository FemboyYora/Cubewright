// include/ui/overlays/task_overlay.h
// 全屏任务进度遮罩：用于模型导入/加载/卸载等耗时操作（全屏纯色 + 居中标题/百分比 + 进度条，
// 样式与ui/screens/loading.cpp的加载界面一致），显示期间拦截鼠标/热键输入。
#pragma once

namespace Cubewright::UI {

class TaskOverlay {
public:
    // 开始显示（titleKey为语言键，如"task.importing_model"）；会保存并接管全局模态输入标志
    static void Begin(const string& titleKey);
    // 更新标题（语言键）与进度0..1
    static void SetTitle(const string& titleKey);
    static void SetProgress(float progress);
    // 结束显示并恢复输入标志
    static void End();

    static bool IsActive();
    static float GetProgress();

    // 每帧调用（在UI渲染阶段、其它面板之后；ImGui绘制层位于场景画面之上）
    static void Render();

private:
    inline static bool s_active = false;
    inline static string s_titleKey;
    inline static float s_progress = 0.0f;
    inline static bool s_prevModalOpen = false;
};

} // namespace Cubewright::UI
