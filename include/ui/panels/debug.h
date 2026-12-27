// include/ui/panels/debug.h
#pragma once
namespace Cubewright::UI {

class DebugPanel {
public:
    // 渲染调试面板
    static void Render(Camera* camera);
    // 调试面板底部Y坐标（屏幕坐标），用于让控制面板紧贴其下方布局
    static float LastBottomY();
    // F3“显示光源”：在各光源位置绘制高亮立方体线框（叠加层，任意渲染管线可用）
    static void RenderLightGizmos(Camera* camera);
    // 鼠标选中的模型/预制体：按世界空间包围盒绘制高亮线框（编辑/预设库中叠加显示）
    static void RenderSelectionGizmo(Camera* camera);
    // 是否显示光源（F3面板勾选项控制，状态在本次运行内保持）
    inline static bool s_ShowLights = false;

private:
    inline static float s_LastBottomY = 0.0f;
};
}   // namespace Cubewright::UI
