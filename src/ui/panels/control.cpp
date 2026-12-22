// src/ui/panels/control.cpp
// 控制面板（F3）：调节相机移动速度等运行时控制参数。
#include "pch.h"
#include "ui/panels/control.h"

namespace Cubewright::UI {

// 渲染控制面板（F3）。光追/路径追踪相关控件已迁至设置-图像>渲染管线。
void ControlPanel::Render(Camera* camera) {
    ImGui::Begin(L("panel.control").c_str());

    // 相机移动速度
    ImGui::SliderFloat(L("panel.move_speed").c_str(), &camera->attribute.movementSpeed, 1.0f, 30.0f);

    ImGui::End();
}
}   // namespace Cubewright::UI
