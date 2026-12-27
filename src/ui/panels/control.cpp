// src/ui/panels/control.cpp
// 控制面板（F3）：调节相机移动速度等运行时控制参数。
#include "pch.h"
#include "ui/panels/control.h"
#include "ui/panels/debug.h"

namespace Cubewright::UI {

// 渲染控制面板（F3）。光追/路径追踪相关控件已迁至设置-图像>渲染管线。
// 布局：无标题栏、不可移动、不可缩放，紧贴在调试面板正下方。
void ControlPanel::Render(Camera* camera) {
    const float gap = US::S(6.0f);
    const ImVec2 pos(US::S(10.0f), DebugPanel::LastBottomY() + gap);
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.35f); // 与调试面板一致的半透明背景

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::Begin(L("panel.control").c_str(), nullptr, flags);

    // 相机移动速度
    ImGui::SliderFloat(L("panel.move_speed").c_str(), &camera->attribute.movementSpeed, 1.0f, 30.0f);

    // 显示光源：在各光源位置绘制高亮立方体线框，便于观察光源位置
    ImGui::Checkbox(L("panel.show_lights").c_str(), &DebugPanel::s_ShowLights);

    ImGui::End();
}
}   // namespace Cubewright::UI
