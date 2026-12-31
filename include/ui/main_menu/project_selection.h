// include/ui/main_menu/project_selection.h
#pragma once
#include "ui/main_menu/base.h"

namespace Cubewright::UI::MainMenu {

class ProjectSelection : public MainMenuBase {
// private

    static void ProjectCard(const ProjectItem& project, int id, float width, float height);
public:
    static void Render();
};
} // namespace Cubewright::UI
