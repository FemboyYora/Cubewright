// include/ui/panels/debug.h
#pragma once
namespace Cubewright::UI {

class DebugPanel {
public:
    // 渲染调试面板
    static void Render(Camera* camera);
    // 调试面板底部Y坐标（屏幕坐标），用于让控制面板紧贴其下方布局
    static float LastBottomY();

private:
    inline static float s_LastBottomY = 0.0f;
};
}   // namespace Cubewright::UI
