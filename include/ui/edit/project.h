// include/ui/edit/project.h
#pragma once

namespace Cubewright::UI {
class EditPanel;

class ProjectPanel {
    friend class EditPanel;
    static void ProjectPreview();
    static void SaveCurrentProject();
    static void ClearCurrentProject();

public:
    static void Render();
    static void DrawToast(); // 保存/重置成功提示（由主循环每帧调用）

};
} // namespace Cubewright::UI

using ProjectPanel = Cubewright::UI::ProjectPanel;
