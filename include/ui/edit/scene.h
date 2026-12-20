// include/ui/edit/scene.h
#pragma once
#include "managers/scene.h"

namespace Cubewright::UI {
class EditPanel;

class ScenePanel {
    friend class EditPanel;
    static void ScenePreview();
    static void SaveCurrentScene();
    static void ClearCurrentScene();

public:
    static void Render();
    static void DrawToast(); // 保存/重置成功提示（由主循环每帧调用）

};
} // namespace Cubewright::UI

using ScenePanel = Cubewright::UI::ScenePanel;
